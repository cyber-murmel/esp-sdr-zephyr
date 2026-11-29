## Implementation

### Code map

| File | Role |
| --- | --- |
| `lib/ieee802154/ieee154_phy.c`, `include/esp_sdr/ieee154_phy.h` | Portable PHY: RX discriminator, despreader, frame state machine; reference TX modulator; CRC-16. No Zephyr dependencies. |
| `lib/ieee802154/ieee154_dsp.h` | The driver's signal processing as portable inline C, shared with the unit test: DAC words from slot templates, the receive mix and decimation, and the measurement helpers. |
| `lib/ieee802154/ieee154_esp_sdr.c`, `include/esp_sdr/ieee154_esp_sdr.h` | The `ieee802154_radio_api` driver (device `esp_sdr_154`, `CONFIG_ESP_SDR_IEEE802154`) and its diagnostics. |
| `tests/bench/wpan/` | The `wpan` shell: test frames and counters on the software radio (S3) or a native radio (C6). |
| `tests/unit/ieee154_phy/`, `tests/unit/ieee154_dsp/` | Unit tests (twister, native_sim) of the PHY and of the driver's chain. With `IEEE154_TABLES` set they also print the PHY's error rate table and the driver chain's decimator table (`scripts/unit-tables.sh`). |

[wpan](../../../tests/bench/wpan/README.rst) runs the same `wpan` shell on the S3 software radio and on the
C6 native radio. `tests/bench/wpan/tools/interop.py` runs frames both ways between them; the regression
test is in [Testing](../../dev/testing-regression.md#ieee802154_link).

### PHY API

All sample buffers are interleaved int16 I/Q at 4 MS/s.

| Function | Purpose |
| --- | --- |
| `ieee154_phy_init()` | Builds the 16 chip sequences and their discriminator-domain references. Call once. |
| `ieee154_phy_set_rx_cb(cb, user)` | Registers the callback that receives each CRC-valid PSDU (including FCS), its length and an LQI. |
| `ieee154_phy_rx_block(iq, n)` | Feeds the next n complex samples. Blocks must be consecutive; state carries across calls. |
| `ieee154_phy_rx_reset()` | Drops a frame in progress, before a block that does not follow the last one. |
| `ieee154_phy_set_hdr_cb(cb, user)` | Registers a callback for frames coming in: the length and the predicted end at the PHR, then each further byte while it returns true (the driver's ACK decision). |
| `ieee154_phy_rx_position()` | Samples fed so far; in a callback, up to the sample being decided. |
| `ieee154_phy_modulate(psdu, len, amp, out, max)` | Writes SHR + PHR + PSDU as I/Q. Needs (6 + len) x 128 + 4 samples; returns 0 if `max` is too small. |
| `ieee154_phy_append_fcs(buf, n)` | Appends the little-endian FCS; returns the new length. |
| `ieee154_phy_chips(sym)` | The 32 chips of a symbol, chip c0 in the MSB. |

### The driver

#### Tuning

The LO sits 4 MHz below the channel; why is in [Tuning](../../radio/tuning.md#lo-placement).

#### Gapless receive

- **Needs** `CONFIG_ESP_SDR_RING` and SMP.
- **Ring.** The 16 MS/s ring on CPU 1 takes every fourth sample at the phase where the mix by -fs/4
  is 1, into a sample ring in internal RAM, and the PHY thread drains it on CPU 0.
- **Why not the boxcar.**
  - Summing four, the boxcar, reaches about 8 dB further on the air.
  - The ring keeps up with its sums only in units of 2048 samples.
  - In those units the PHY decides a frame too late for its ACK, so the driver downsamples.
  - The ring's side of the trade-off is in
    [Decimation by four](../../samples/rings-s3.md#decimation-by-four), this side's numbers in
    [Driver chain and on the air](#driver-chain-and-on-the-air).
- **Kconfig.** `CONFIG_ESP_SDR_IEEE802154_RX_SUMS` sums in builds without ACKs;
  `CONFIG_ESP_SDR_RING_BOX4`, selected by the driver, builds both.
- **PHY cost.** About 40 cycles per sample (53 before its hunting loop of its own, which takes
  99.8 % of the samples), against a budget of 60, some 70 % of CPU 0.
- **IRAM.** In the S3 wpan image the PHY's per-sample code runs from IRAM (`tests/bench/wpan/place.h`,
  which the build without the Wi-Fi driver had room for).
- **Units.** The ring runs in units of 1024 samples (64 us): the PHY decides a frame about 120 us
  after its end. With ACKs on it rotates through two banks and keeps the third for the ACK
  waveform.

#### Transmit

- `esp_sdr_tx_dac_play_gen()`, a generator mode of the DAC stream, plays the frame gapless at
  40 MS/s from 18 half-sine slot templates, one chip period each, with the +4 MHz offset
  included.
- A transmission stops the ring and restarts it afterwards.
- A block that is filled late ends the session with silence and the call returns `-EIO`.

#### Receiving ACKs

- A frame with the AR bit makes `tx()` wait for its ACK (`IEEE802154_HW_TX_RX_ACK`).
- The generator session ends at the frame's last sample, the front end is back in RX 50 us later,
  and one 1 ms bank capture then holds an ACK sent after the 192 us turnaround.
- No ACK returns `-ENOMSG`.
- ACKs are consumed by the driver; the L2 never sees them.

#### Without the L2

- Without `CONFIG_NET_L2_IEEE802154` the driver is a plain device with a frame callback
  (`ieee154_esp_sdr_set_rx_cb()`): raw 802.15.4 mode would compile out the interface layer the
  Wi-Fi driver needs.
- The callback runs on the PHY thread with the PHY lock held and must not call back into the
  driver.

#### Diagnostics

- `ieee154_esp_sdr_set_invert()` conjugates RX (after the mix) or TX, to check a peer's I/Q
  convention.
- `ieee154_esp_sdr_measure()` and `_dump()` capture 1 ms at the current channel: carrier offset,
  power, chip phase step histogram, or the samples themselves for the host.
- A breadcrumb trail and the PCs of a stalled CPU 0 are kept in RTC memory across resets <!-- term-ok -->
  (`wpan crash`).

#### Memory

The driver keeps its stacks and tables in `ESP_SDR_HIGH_RAM`
([Code placement](../../dev/code-placement.md)).

