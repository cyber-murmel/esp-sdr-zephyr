# Transmit

<!-- nav-start -->
Previous: [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md) · Up: [Samples in and out](index.md) · Next: [Paced streams](paced.md)
<!-- nav-end -->

This page shows how samples reach the antenna from memory or a host. It covers loop transmit and gapless streaming on the ESP32-S3, loop transmit on the ESP32-C5 and ESP32-S31, the carrier and the turnaround. CPU-paced transmit is in [Paced streams](paced.md).

The word format is in [The sample chain](chain.md#sample-word-formats). Addresses and bit fields are in [Transmit registers](../dev/transmit-registers.md).

## Turning the chain on

Before samples reach the antenna, the transmit chain must be on.

- **ESP32-S3 and ESP32-C6.** The chain comes on by forcing the front end on and calling the vendor routines; both are described in [Transceiver](../radio/transceiver.md), [ESP32-S3 registers](../dev/registers-esp32s3.md) and [ESP32-C6 registers](../dev/registers-esp32c6.md).
- **Switch cost.** What these calls cost is under [Front-end switch cost](#front-end-switch-cost).
- **ESP32-C5.** Both transmit paths, paced and loop transmit, work after the vendor CW turned the chain on and its tone stopped.
- **ESP32-S31.** The carrier turns the chain on, as the next section describes.

### ESP32-S31

- Chain on is the carrier's start at the LO as tuned ([Carrier](#carrier)), then the vendor call that stops the tone.
- That call turns both tones' enables off and hands the DAC back to the TX DC value, the chain left on. There is no retune.
- Chain off is the carrier's stop, then receive as at startup. At a fixed gain the floor afterwards is within 1.5 dB of before (M).

:::{dropdown} Vendor calls of the chain
- The call that stops the tone is libphy's `phy_stop_tx_tone_new()`.
- The ROM's `phy_stop_tx_tone()` tail-calls `phy_dac_scale_set(1)` and is not used.
:::

## Carrier

On the ESP32-S31, `esp_sdr_tx_tone_start()` runs the vendor's carrier test without its Wi-Fi channel:

- First the PHY bus goes into debug mode, the TX front end comes on and a TX gain is set.
- Then the tone starts at the LO the library tunes.
- Ending the carrier returns the PHY to its work mode, and the next capture receives as before (the floor within 1.5 dB, M).
- Loop transmit drives the engine itself ([Loop transmit on the C5 and S31](#loop-transmit-on-the-c5-and-s31)), so the vendor's memory dump calls stay empty.
- The attenuation and the levels it gives are in [Gain](../radio/gain.md#level-per-chip), the carriers' frequency error in [Impairments](../radio/impairments.md#clock-offset-between-boards).

:::{dropdown} Vendor calls of the carrier
- The test is librftest's `wifiscwout()`.
- The PHY bus enters debug mode through the ROM's `phy_txcal_debuge_mode_()`.
- The tone starts with libphy's `phy_start_tx_tone_step_new(1, kHz, att, 0, 0, 0)`.
- `phy_txcal_work_mode()` ends it.
- `fedump_wr_txmem()`, `fedump_rd_txmem()` and `fedump_rd_rxmem()` are empty here, a lone `ret`.
:::

## Snapshot play and loop transmit on the ESP32-S3

The ESP32-S3 plays words out of its banks ([SRAM bank ownership](chain.md#sram-bank-ownership)).

### Snapshot and loop

- Snapshot play (`esp_sdr_tx_play()` and `esp_sdr_tx_sweep()`) plays prepared words from the bank.
- The sweep call synthesizes each segment of up to 16380 samples while the DAC is idle, so it pauses between segments.
- The chirp's phase follows absolute time and stays unbroken across segments.
- Loop transmit (`esp_sdr_tx_loop_*()`) wraps only while the trigger bit is held. Pulsing the bit plays one pass.
- Retriggered snapshot play, `esp_sdr_tx_play_for()`, leaves a hole of about 1.35 us each time (M).

:::{dropdown} Sweep accuracy
Within a segment the amplitude is flat to 1e-5 and the phase within 4.3e-4 rad of the exact chirp, for any sweep the call accepts. The unit test is `tests/unit/tx_sweep`, in host float32.
:::

### Rates

- Loop transmit runs at 80 or 40 MS/s.
- How much modulation error ratio (MER) the DAC loses at 40 MS/s is in [QAM and OFDM](../modem/qam-ofdm.md).
- The 18 power steps are in [Gain](../radio/gain.md#tx-gain-ladder).

## Gapless streaming

`CONFIG_ESP_SDR_TX` streams samples to the DAC gapless, at 40 MS/s / n. It needs `librftest.a` and PSRAM. [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) and [osmosdr](../../apps/osmosdr/README.rst) feed it from a host. Over USB full speed it reaches 400 kS/s of 8-bit items, 100 % on air (M, [Sample rates per board](rates.md)).

### PSRAM ring and bank fill

- The network thread writes samples into a ring in PSRAM of 256k samples.
- The leader's filler stages each block's input in internal RAM and interpolates it into the idle one of two 64 KiB banks.
- It flips the bank select at the block's sample time, on a precomputed cycle of the leader's CPU.
- The DAC loops over the selected bank, so the output is gapless and locked to real time.

:::{dropdown} Registers and files of the ring
The ring is in `esp_sdr_tx_dac.c`. The loop holds `DAC_TRIG` bit 19 and uses `LOOP_LEAD`, `LOOP_STEP` and `LOOP_TAIL`.
:::

### Interpolation

- The interpolation runs on the S3's vector unit, or in the C fallback split across both cores.
- It is linear, to the DAC's 40 MS/s.
- What that leaves of the images is under Limitations in [osmosdr](../../apps/osmosdr/README.rst).

### Pacing from the host

- Input that arrives late plays as zeros.
- In osmosdr, USB flow control paces the host about 50 ms ahead of the air.

### Generator mode

`esp_sdr_tx_dac_play_gen()` is a generator mode of the DAC stream. The 802.15.4 driver transmits its frames with it ([IEEE 802.15.4](../modem/ieee802154.md)).

## Loop transmit on the C5 and S31

The dump engine plays words out of memory once, a number of times or endlessly, while the CPU runs on. The library calls are `esp_sdr_replay_*()`, with `CONFIG_ESP_SDR_REPLAY`. The C6 has no loop transmit in the library.

The engine owns its memory while it plays ([SRAM bank ownership](chain.md#sram-bank-ownership)).

### ESP32-C5

- The engine plays up to 16383 words out of the bank, at 80 MS/s or at 40 MS/s.
- A repeat count plays the passes back to back. Repeat count 0 with the loop flag plays until the run flag clears.
- The seam of an endless loop is invisible: a C6 capture folded at the loop period shows no step above 1 degree (M).
- Restarting a finished pass from the CPU leaves a hole of 35 to 37 samples at 80 MS/s (M), so periodic content uses the repeat count.
- The level follows the samples times the DAC scale; see [Gain](../radio/gain.md#level-per-chip).

The register fields, the rate bit and the cycle counts are in [Transmit registers](../dev/transmit-registers.md#esp32-c5-dump-engine).

### ESP32-S31 loop transmit

The S31 has a DAC reader in the third word of the dump block, where the C5 has its trigger. No vendor code, ROM or upstream program writes it, so all of this was measured (M). The setup is in [Transmit registers](../dev/transmit-registers.md#memory-groups).

#### Fields

The fields are as on the C5 but for the rate. There is no rate bit, and a finite pass does not hold its last word. The field table is in [Transmit registers](../dev/transmit-registers.md#fields).

#### Rates

The rate is the capture's rate field: 80, 40 or 20 MS/s at a CPU clock of 320 MHz. The other field values are unmeasured. The table is in [Transmit registers](../dev/transmit-registers.md#rate-field).

#### Memory

- It plays the memory group that the dump control register hands the engine, from its first word.
- Writing that register during play moves it to a second group, from the same index. This was heard on air (M).
- With nothing owned it plays nothing: a receiver's spectrum shows the tone with group 2 owned and none with nothing owned (M). The DONE flag does not tell owning group 2 from owning nothing: it rises in both.
- Whether it plays the upper group was not measured on air: its log has only the DONE flag, and that proves nothing.
- The index wraps at the group's 32768 words.
- It writes nothing, and the CPU runs on while it plays.

Addresses, dates and the log are in [Memory groups](../dev/transmit-registers.md#memory-groups). What the library reserves is in [SRAM bank ownership](chain.md#sram-bank-ownership).

#### Words and level

- The words are the TX DC value's, with the chain on as for the paced path.
- The DAC scale bytes and the levels they give are in [Gain](../radio/gain.md#level-per-chip).
- The image, the LO leakage and the level of a tone are in [Impairments](../radio/impairments.md#transmit-per-chip).

#### Interpolation around the loop

MicroPython's `esdr.tx_start(..., repeat=True)` loops a buffer through this engine ([micropython](../../apps/micropython/README.rst)):

- It plays out of the TCM group below the bank while the CPU runs on, until `tx_stop()` or `count` samples.
- The buffer is interpolated around the loop by a windowed sinc.
- The rate is the highest of 80, 40 and 20 MS/s that is a whole multiple of the sample rate.
- It must also hold the buffer in 32768 words: at most 409 pairs at 250 kS/s (D).
- `tx_scale()` refills it, a pause of some milliseconds.
- The app's one LVGL draw buffer keeps the image below that group.

#### Streaming over Ethernet

[vrt_49_2](../../apps/vrt_49_2/README.rst) streams the S31's DAC from the network, and receives, one at a time. CPU 1 flips whole TCM groups between the engine and the filler, at 20 MS/s clean or 40 MS/s marginal (M), with the library of [Transmit stream library](../dev/txs.md).

## Turnaround

Receive and transmit share one physical RF front end and antenna pin.

- `esp_sdr_lock` makes them mutually exclusive in time.
- `esp_sdr_set_turnaround()` sets the settle delay, and an optional retune, when the direction switches.
- The default switch with a retune takes about 3 ms (S), most of it the retune's settle. See [Tuning](../radio/tuning.md#retune-time).
- Without a retune, 50 us of settle is enough for packet links: `esp_sdr_set_turnaround()` with 50 us and no retune.

### Front-end switch cost

On the XIAO S3 against the C6 the switch takes 143 to 156 us from receive to transmit and 140 to 158 us back (M). The two gain calls are half of it. The per-call cycles and the bench date are in [Transmit registers](../dev/transmit-registers.md#front-end-switch-cost).

The 802.15.4 ACK's switch to TX leaves out the settle wait ([IEEE 802.15.4](../modem/ieee802154.md)).

### Snapshot play from a ring run

A ring run can play one snapshot and go on receiving, with a spare bank for the waveform: [Gapless receive](rings-s3.md#spare-bank-and-snapshot-play-from-a-run).

### ESP32-C5 half duplex

- The C5 is half duplex only: while the chain transmits, the receive output freezes at a constant.
- Turning the receive power and clock back on revives the receiver and stops the transmitter.

:::{dropdown} Vendor calls of the C5 turnaround
The calls are `phy_pbus_xpd_rx_on()` and `phy_set_rxclk_en()`.
:::

## Further reading

- **Use it:** [Gapless receive](rings.md): the ring paths that receive.
- **Go deeper:** [Transmit stream library](../dev/txs.md): the library behind Ethernet streaming.
- **Evidence:** [Rate measurements](../dev/rate-measurements.md): the transmit rate of each board.
- **Look up:** [Transmit registers](../dev/transmit-registers.md): addresses, fields and bench dates.

<!-- nav-start -->
Previous: [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md) · Up: [Samples in and out](index.md) · Next: [Paced streams](paced.md)
<!-- nav-end -->
