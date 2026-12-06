## Sending ACKs

### Why ACKs matter

Built on 2026-10-12: the S3 acknowledges frames to its address from inside the ring run, 192 us
after their end in more than 99 % of the cases.

- Zigbee and Thread need an ACK for every unicast frame to the node that has the AR bit set.
  Without it the sender retries three times and reports the frame as lost.
- So a node that cannot send one in time cannot even join a network as an end device: the
  association response from the parent asks for an ACK.
- Before this, the S3 software radio received 802.15.4 frames and the ACKs to its own frames, but
  its ACK left milliseconds late. The ring handed samples over in units of 768 us, the PHY lagged
  most of a unit behind, and stopping the ring and starting a DAC session took a millisecond
  each.

### The deadline

- **Turnaround.** An Imm-Ack starts aTurnaroundTime after the last symbol of the frame it
  acknowledges: 12 symbols, 192 us.
- **Sender's wait.** The sender waits macAckWaitDuration = 54 symbols (864 us) from the end of its
  frame for the whole ACK: 20 (backoff period) + 12 (turnaround) + 10 (SHR) + 12 (PHR and the
  5-byte frame).
- **Latest start.** The ACK lasts 22 symbols (352 us), so a sender that follows the formula
  accepts an ACK that starts up to 32 symbols, 512 us, after its frame.
- **The peer's limit binds.** Neither the Espressif HAL nor Zephyr's ESP32 driver sets the
  ESP32-C6's ACK timeout (`IEEE802154_ACK_TIMEOUT_REG`, 16 bits in units of 16 us), so the C6 runs
  on the hardware default; `esp_ieee802154_get_ack_timeout()` reads it.
- **Measured on the C6:** the ACK timeout is 1728 us (`wpan status` on the C6: 108 units of
  16 us, the hardware default). Far more lenient than the 864 us of the standard; other peers will
  not be.
- **Target.** Start 192 us after the frame. Earlier is not better (the sender may still be turning
  its receiver on); later is accepted up to the peer's limit and counted; an ACK that would start
  beyond the limit is skipped.

### Measurements before the build

Measured on 2026-10-12 on the XIAO S3 against the C6, coax with 30 dB between them, channel 15
unless noted.

The tools for them stay in the tree: the ring's unit length as a run parameter
(`esp_sdr_ring_cfg::unit_pairs`), `esp_sdr_ring_now()`, `ieee154_phy_rx_position()`, the
driver's verdict counters, `wpan set unit` and `wpan bench ack` (see
[wpan](../../../tests/bench/wpan/README.rst)).

#### Verdict latency

From the frame's last sample to the PHY's frame callback, read from the ring's live sample index,
200 frames of 16 bytes:

| Unit (samples) | min | avg | max (us) |
| --- | --- | --- | --- |
| 12288 | 751 | 917 | 1067 |
| 4096 | 272 | 522 | 865 |
| 2048 | 146 | 273 | 829 |
| 1024 | 84 | 104 | 177 |

With 100-byte frames on channels 11 to 25 at 1024: average about 118 us, maxima 135 to 414 us
(the tail is CPU 0 contention, see [Open](#open)).

#### Unit size

The ring keeps up at 1024-sample units after a faster downsampling path
([Unit size and cost](../../samples/rings-s3.md#decimation-by-four)). The driver now runs 1024-sample
units always: with the faster path, 12288-sample units arrive as one burst larger than the PHY's
"fell behind" margin, and 73 of 200 frames were lost that way.

#### ACK waveform

Measured with `wpan bench ack` and `wpan status` on the XIAO S3 and the DevKitC (2026-11-24):

| | Scalar per-slot build (before) | Shift register, vector copy (now) |
| --- | --- | --- |
| chips | 2.6 to 3.8k cycles (16 us) | about 7 to 9k cycles in thread context |
| all 14100 words, thread context | 60 to 67k cycles (251 to 278 us) | 48 to 52k cycles (scalar fallback) |
| from slot 416 (sequence number, frame pending bit, FCS), thread context | 24.6k cycles (103 us) | 20.0 to 20.3k cycles |
| from slot 416 as the ring builds it (vector unit, interrupts off) | 24.6k cycles | **11.9k cycles (49 us)**, 41 cycles a slot |
| longest 400-word slice between ring polls | not recorded | 1.9 to 2.9k cycles |

The vector copy (five 128-bit load and store pairs a slot) is taken only with the vector unit
enabled, interrupts masked and both pointers 16-byte aligned, as in the ring; thread context and
native_sim take the scalar path. Over the air the ACK timing did not change: as responder the XIAO
fired 767 of 852 due ACKs before and 770 of 857 after, none late either way (the rest were frames
the sender's radio missed on this desk).

#### Front end

The switch between RX and TX and its cost per ROM and PHY call are in
[Front-end switch cost](../../samples/transmit.md#front-end-switch-cost). The ACK's switch to TX
leaves out the 50 us settle wait.

### How it is built

With `CONFIG_ESP_SDR_IEEE802154_AUTO_ACK` (default y) the driver reports
`IEEE802154_HW_RX_TX_ACK` and `IEEE802154_HW_FILTER`.

#### Ring

The ring (`esp_sdr_ring_cfg::spare_bank`, `esp_sdr_ring_burst_*()`) keeps bank 2 for the ACK
waveform, plays it once at a unit boundary after the frame's end and restarts the capture. It is
described in [Spare bank and snapshot play from a run](../../samples/rings-s3.md#spare-bank-and-snapshot-play-from-a-run).

#### PHY

`ieee154_phy_set_hdr_cb()` reports the length and the predicted end at the PHR and each further
byte ([PHY API](#phy-api)).

#### Driver

- **Decision.** It decides from the frame control, PAN ID and destination address (`filter()`,
  not in promiscuous mode) whether an ACK is due.
- **Arming.** It arms with the sequence number, fires `ack_delay` (192 us) after the end when the
  FCS passes, and cancels when the PHY is past the end without a verdict.
- **Precomputed waveform.** The first 416 slots of every ACK (preamble, SFD, PHR, frame control
  low nibble) go to bank 2 before each run.
- **Priority.** While armed the PHY thread does not sleep and runs at
  `CONFIG_ESP_SDR_IEEE802154_ACK_PRIORITY`.
- **Not sent:** Enh-Ack (frame version 2), ACKs to frames without a destination address as PAN
  coordinator, the frame pending bit (always 0, so no table for polling end devices).

#### wpan

The ACK commands (`wpan set ack`, `wpan bench acktx`) and the counters in `wpan status` are in
[wpan](../../../tests/bench/wpan/README.rst).

### Results

Measured with the C6 sending to the S3 (`wpan tx 200 10 <payload> 0x0001 1`; the C6 reports ok
when its hardware got the ACK), coax with 30 dB:

| Case | Result |
| --- | --- |
| Channel 15, payloads 8, 16, 50, 100 bytes | 200 of 200 ACKs each |
| Channels 11, 20, 25, payloads 8 and 100 | 197 to 200 of 200; each miss a frame the S3 did not receive (the PHY's sample skips, see [Open](#open)) |
| Promiscuous, broadcast, another address | no ACK sent |
| Start after the frame's end | 192 us for 397 of 400; the rest up to about 350 us |
| Verdict (FCS checked) after the end | average 115 to 125 us, at most 150 to 226 us |
| Front end in TX after the end | 86 us typically, at most 208 us (waveform still being built after the stop for short frames) |
| Capture running again after the end | about 670 us (the ACK ends at 544 us) |

Steps that got there:

- The front end's 50 us settle no longer delays an ACK: late ACKs 35 of 400 went to 0.
- The PHY thread's raised priority while armed: late ACKs 34 to 17 of 400 before that.
- The interop test (frames both ways, the S3's own ACK requests) passes as before on the two-bank
  ring.

