# Gain

<!-- nav-start -->
Previous: [Tuning](tuning.md) · Up: [The radio](index.md) · Next: [Filters](filters.md)
<!-- nav-end -->

This page explains how to set the receive gain and the transmit power, what the hardware AGC does, and where gain control breaks. Start with "Use it". It builds on the gain blocks of [Transceiver](transceiver.md), which list the registers.

## Concept

### Gain index

The receive gain is one number, the gain index. `esp_sdr_rx_set_gain()` takes a fixed index or `ESP_SDR_RX_GAIN_AUTO`, which leaves the gain to the hardware AGC (automatic gain control). `esp_sdr_rx_gain_max()` returns the largest calibrated index. [The S3 register page](../dev/registers-esp32s3.md#register-agc_force_reg-0x6001c02c) lists the noise floor with a 50 ohm load per index.

### Level per index

Each step of the gain index lowers the level by about 1 dB (D): from index 60 to 28 it falls 32.7 dB. An ESP32-S3 running the Ubertooth app read one transmitter, an ESP32-C6 at a fixed power, at nine indexes.

![Line chart of the level against the gain index, from 0 dB at index 60 down to 32.7 dB lower at index 28, nine measured points.](gain-level.svg)

*Each step of the gain index lowers the level by about 1 dB: from index 60 to 28 it falls 32.7 dB.*

The table is the same data as the figure. Each value is {term}`measured` (M); the setup is in the [bench log](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11).

| Gain index | Level, dB lower than at 60 | Grade |
|---|---|---|
| 60 | 0 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 56 | 6.1 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 52 | 8.4 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 48 | 11.4 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 44 | 17.0 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 40 | 21.1 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 36 | 25.2 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 32 | 28.6 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |
| 28 | 32.7 | [M](../dev/gain-measurements.md#level-and-noise-floor-per-index-bench-2026-11-11) |

A lower index does not buy sensitivity:

- At index 60 the host's Bluetooth adapter and the C6 at its default power arrive at full scale. Their packets come out with bit errors or not at all (M).
- The stream's noise floor falls only 4.5 dB from index 60 to 50 and stays at -66 to -70 dBFS a bin below that (M).
- The receiver after the gain stage sets that floor, not the 8 bit ring: a ring four times finer moved it 1 to 2 dB (M).
- So below index 50 every step down costs sensitivity. On ambient advertisers gain 60 heard 38 to 44 devices, gain 50 29 to 36 (M).
- The Ubertooth app's default stays 60. `ubt rx gain` sets another for a connection close by.

## Use it

### librftest.a

A fixed receive gain and the transmit power steps use Espressif's `librftest.a`, fetched with `west blobs fetch esp-sdr-zephyr`. `CONFIG_ESP_SDR_RFTEST` (default y) links it.

| Needs `librftest.a` | Through |
|---|---|
| a fixed receive gain on the S3, C6 and C5 | `force_rx_gain()`; `ESP_SDR_RFTEST` links the C5's librftest for it |
| the S3's 18 transmit power steps | `force_tx_gain()`, `force_txon_mode()` |
| S3 transmit streaming, `CONFIG_ESP_SDR_TX` (needs PSRAM too) | `lib/esp_sdr/Kconfig` |
| the paced streams of the C6, C5 and S31, `CONFIG_ESP_SDR_PACED` | `lib/esp_sdr/Kconfig` |
| the S31's whole radio, always | it comes up through `esp_phy_rftest_config()`, which lives in that library |

- [ESP-SDR on Zephyr](../../README.rst) says `CONFIG_ESP_SDR_RFTEST=n` leaves transmit out.
- The Kconfig help (`lib/esp_sdr/Kconfig`) says the receiver then runs on the hardware AGC only and transmit keeps the PHY's own power setting.
- The ESP32 has no such blob: it forces its gain by writing the AGC force register directly.

### Clip guard

A receiver at a high gain clips a transmitter close by. The clip guard (`CONFIG_ESP_SDR_GAIN_GUARD`) takes the receive gain down a level when packets reach full scale. It takes it up again after a quiet hold, a hold that grows when the source comes in bursts.

The header `esp_sdr_gain_guard.h` documents its thresholds. [ubertooth](../../apps/ubertooth/README.rst) shows its use (`ubt rx gain guard`).

The Ubertooth app's guard holds twice as long each time it has to step down again within a minute of stepping up, from 10 s up to 160 s. The bench compared it with the old guard (M, [log](../dev/gain-measurements.md#clip-guard-doubling-bench-2026-11-12-night)):

- Sniffing under the guard, advertisers near the S3 took either version of the guard, with or without the doubling, down to the last level within seconds.
- The old guard, given two such pauses, climbed and came back down twice. It made more changes and let more packets reach full scale than the doubling version.
- Such sources are the ones a channel at DC takes worst: at gain 60, without the guard, they reach the ADC far past full scale ([Impairments](impairments.md#adc-clipping-products)).

## Per chip

### Gain tables per chip

[Transceiver](transceiver.md#baseband-amplifier-and-agc) gives the register field that holds the largest calibrated index. Where the tables differ:

- **ESP32-C5:** the largest calibrated gain index is 77 at 2412 MHz and 83 at 5500 MHz. Its DC grows with the index ([Impairments](impairments.md#esp32-c5)).
- **ESP32-S31:** a forced index only reads as itself when its low-table word is mirrored into the high table. Quiet-band noise rises monotonically with the index, 22 dB over the table (M, max 71 here).

### Level per chip

On the S3, `esp_sdr_tx_set_gain()` picks one of 18 power steps ([TX gain ladder](#tx-gain-ladder)). The other chips have no gain ladder. What sets the transmit level:

| Chip | Path | What sets the level | Result | Grade |
|---|---|---|---|---|
| ESP32-C6 | TX DC value, paced | the `power` argument: the vendor CW's backoff, 8 quarter dB a step ([Transceiver](transceiver.md#transmit-gain)) | none | not measured |
| ESP32-C5 | TX DC value and dump engine | the samples times the DAC scale, one byte per branch | the vendor tone's power step does nothing: steps 0 to 15 gave the same level | M, {term}`disputed` |
| ESP32-S31 | carrier from the tone generator | the attenuation, in quarter dB, from the vendor's least, 24, to the generator's most, 127 | 1.4 dB a step of 6; 21 dB from the strongest to the weakest | M |
| ESP32-S31 | TX DC value, paced | the samples only: neither the DAC scale bytes nor the tone's attenuation changes it | sample I 100 is -21.6 dBFS on the XIAO at gain 10, the same on Q and for -100 | M |
| ESP32-S31 | dump engine, loop transmit | the samples; the DAC scale bytes act here, but not as a gain | against `0xff`: `0x40` is +10.7 dB, `0x10` +3.9 dB and `0x80` -30 dB <!-- hex-ok --> | M |

- On the C5 the tone stop leaves full scale, and the library sets 15 as upstream does.
- The [osmosdr serial](../../apps/osmosdr/doc/serial.rst) README gives 0 to 15 in 2 dB steps for the C5, which disagrees. The [bench log](../dev/gain-measurements.md#transmit-level-per-chip-benches-dates-not-recorded) names the sources.
- The S31's dump engine keeps the full scale byte unless asked.

### TX gain ladder

On the S3, `esp_sdr_tx_set_gain()` picks one of 18 power steps, 0 to 17, and `esp_sdr_tx_gain_max()` returns the strongest. Each step goes through librftest's `force_tx_gain()`.

- The ladder spans 46.3 dB and is monotonic (D).
- `esp_sdr_tx_gain_power()` returns a step's vendor target power in quarter dB, relative, not dBm: 4.24 units per dB over the ladder (M).
- The ladder table and the confidence of each statement are in the [bench log](../dev/gain-measurements.md#tx-gain-ladder-bench-2026-10-05).

:::{dropdown} Ladder fields
Each step is the vendor's triple `force_tx_gain(gain, bb, dig)` with its power in quarter dB.

- bb, the baseband gain code, is 0, 0x20, 0x80, 0xa0 or 0x100.
- dig, the digital gain, stays 0.
:::

## Limits

### AGC idles high

On a quiet band the hardware AGC winds the gain up. That raises the floor and costs packets:

- **ESP32-S3:** the AGC idled 24 dB above index 60 and halved the Ubertooth app's catch rate (M, [log](../dev/gain-measurements.md#agc-idles-high-bench-2026-11-11)).
- **ESP32-S31:** on a quiet band the AGC winds up to the top of the gain table, 71 here. The library caps it at index 60 (M).
- **ESP32-C5:** the AGC idles high too. Its DC under the AGC is in [Impairments](impairments.md#esp32-c5).

| ESP32-S31, quiet band | Noise, 8-bit steps rms | Level | DC | Grade |
|---|---|---|---|---|
| AGC at the table's top | 10 | -22 dBFS | 5 to 9 steps off | M |
| capped at index 60 | 2.5 | -34 dBFS | some 2 steps off | M |

:::{dropdown} S31 wind-up index
The PHY sets the index the AGC winds up to in AGC_THRESH_REG to the table's top. `AGC_GAIN_MAX` and `AGC_INIT_INDEX` change nothing there.
:::

### Lost forced gain

A manual receive gain, set with `esp_sdr_rx_set_gain()` and forced through the vendor blob's `force_rx_gain()`, is occasionally lost after minutes of traffic, on either board of the S3 link. The Wi-Fi AGC takes over. With nothing on air it winds the gain up, and the quiet noise floor rises by up to 30 dB (M). The cause is unknown.

Symptoms:

- Carrier sense reads a busy channel all the time.
- A sender waiting for an ACK never transmits again.
- A receiver clips strong frames and decodes bursts of corrupted headers.
- It looks like hardware damage, but re-applying the gain cures it at once.
- Comparing the AGC force register does not detect it: `force_rx_gain()` writes other registers too.

Fix: the library re-forces the gain at a capture when the last force is more than 20 ms old. Each re-force costs 14 to 51 us (M). `esp_sdr_get_stats()` counts them, and `link status` prints them on its engine line.

- A turnaround back to receive also forces the gain.
- A ring run ([Gapless receive](../samples/rings.md)) re-forces between units. A re-force is longer than the slack of short units, which then drop a few samples at each one.
- When debugging this fault, remember that any `link set` in `apps/link` re-applies the whole radio configuration, which hides it.
- The re-force intervals of a ring run and the unit that dropped samples are in the [bench log](../dev/gain-measurements.md#lost-forced-gain-bench-date-not-recorded).

:::{dropdown} Where the re-force lives
`esp_sdr_rx_gain_refresh()` in `lib/esp_sdr/src/esp_sdr_rx.c` does the check, with the interval `GAIN_REFRESH_MS`.
:::

### Receive headroom

Through the S3 link's attenuator, at TX step 4, RX gain 32 is the working point and 44 saturates the receiver (M, MER 4 dB). {term}`MER` is the modulation error ratio of the decoded symbols. [QAM and OFDM](../modem/qam-ofdm.md) gives the MER ceilings per signal. The attenuator is in the [bench log](../dev/gain-measurements.md#receive-headroom-bench-date-not-recorded).

### Transmitter compression

The analog transmit chain compresses on every chip measured, on the S3 long before the DAC words clip.

| Chip | Signal | Where it compresses | Products | Grade |
|---|---|---|---|---|
| ESP32-S3 | OFDM, 116 subcarriers | at an RMS amplitude of 120 DAC units the subcarriers drop to 16 dB MER | at 60 to 90 they reach 26 to 29 dB | M |
| ESP32-C5 | tone | above amplitude times DAC scale of about 1000 to 1500 | third harmonic at -16 dBc with 400 x 15, more below | M |
| ESP32-S31 | tone, paced | from 24000 to 32767 the tone grows only 0.5 dB | the third-order product at -3f rises from -31 to -20 dBc (-41 at 16000) | M |

- **ESP32-S3:** wide multicarrier signals distort in the analog TX path long before the 10-bit DAC words reach full scale. The digital clip counter stays at 0, and lowering the RX gain does not help, which places it in the transmitter. The OFDM default is `amp 90`.
- **ESP32-C5:** at 50 x 15 the image is 32 dB down and the third harmonic 46 dB. Once, the chain came up 28 dB louder with the same settings, a clean tone, not reproduced since ([log](../dev/gain-measurements.md#transmitter-compression-benches-dates-not-recorded)).
- **ESP32-S31:** the compression is the S31's: the knee has the same shape at two XIAO gains 10 dB apart.

:::{dropdown} S31 full scale
Full scale is 16384 (256 DAC counts). The library maps 32767 to 511.
:::

## Results

### Packets against analog gain

The ESP32-C6 in the `apps/pcap` channel mode decoded these packets on channel 37 in 10 s, by analog gain. The app's automatic gain means gain 60 there ([pcap internals](../apps/pcap-internals.md)); the last row is the PHY's own gain control instead.

![Dot chart of packets decoded in 10 s against the analog gain on the ESP32-C6: 16 at gain 30, 48 at 40, 64 at 50, 161 to 214 at 60 and 100 at 64, and 74 with the PHY's own gain control.](gain-packets.svg)

*The C6 decodes the most packets at gain 60, 161 to 214 in 10 s, and fewer at 64, where the nearest transmitters clip.*

The table is the same data as the figure. Each value is measured (M); the setup is in the [bench log](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded).

| Gain | Packets | Note | Grade |
|---|---|---|---|
| 30 | 16 of one device | the noise floor at -20 dBFS | [M](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded) |
| 40 | 48 of 7 devices | | [M](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded) |
| 50 | 64 of 15 | | [M](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded) |
| 60 | 161 to 214 of 23 to 30 | | [M](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded) |
| 64 | 100 | the nearest transmitters clipped | [M](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded) |
| the PHY's own gain control | 74 | | [M](../dev/gain-measurements.md#c6-packets-against-analog-gain-bench-date-not-recorded) |

:::{dropdown} C6 digital gain
The C6's digital gain is 0 dB whatever the analog gain (24 below its 8-bit default): the floor sits some 37 dB under full scale, still a few steps of the 8-bit items.

- With 18 dB of digital gain a nearby 802.15.4 sender clipped and never decoded (M).
- On channel 37, 0 dB of digital gain decoded 1937 Bluetooth LE packets in 15 s, 6 dB 1755, 18 dB 1691 (M).
:::

## Further reading

- **Go deeper:** [Impairments](impairments.md): DC offset, clipping and spurs that gain choices change.
- **Evidence:** [Gain bench](../dev/gain-measurements.md): setups, dates and tables behind each result.
- **Look up:** [Transceiver registers](../dev/transceiver-registers.md): the gain and transmit gain fields per chip.
- **Look up:** [ESP32-S3 registers](../dev/registers-esp32s3.md): the AGC force register and its sources.

<!-- nav-start -->
Previous: [Tuning](tuning.md) · Up: [The radio](index.md) · Next: [Filters](filters.md)
<!-- nav-end -->
