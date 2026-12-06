# Filters

<!-- nav-start -->
Previous: [Gain](gain.md) · Up: [The radio](index.md) · Next: [Impairments](impairments.md)
<!-- nav-end -->

This page covers the analog low-pass filters on both paths and the one digital decimation filter before the samples reach memory. The receive filter sets how wide a band a capture sees and what folds into it at a lower sample rate. It builds on [Transceiver](transceiver.md).

## Receive low-pass filter

### Codes

The filter has one capacitor code per branch, I/Q. A larger code is narrower. Code 0 is the widest setting, not a bypass.

- `esp_sdr_rx_set_lpf()` takes a raw code from 0, the widest, to `ESP_SDR_RX_LPF_MAX`. That is 63, and 127 on the ESP32, whose codes have seven bits.
- `ESP_SDR_RX_LPF_AUTO`, -1, restores the PHY's calibrated setting.
- `esp_sdr_rx_set_bandwidth()` picks a code for a two-sided bandwidth in MHz. 0 selects the widest setting, and a bandwidth outside the characterized range returns `-EINVAL`.
- `probe lpf <rx> [txa [txb]]` in [rfprobe](../../tests/bench/rfprobe/README.rst) sets the codes on the bench: -1 the PHY's, 0 the widest.
- An access to the analog block costs tens of microseconds. So the library writes the codes at front-end setup and on a change, not around every capture ([Analog I2C](../dev/analog-i2c.md#cost)).
- [The S3 register page](../dev/registers-esp32s3.md#register-bbtop_r4-bbtop_r5-0x674-0x675) holds the vendor's scaling from a bandwidth to a code.

The [capture](../../samples/capture/README.rst) app's sample output shows the receiver's noise shaped by the filter, at code 0 against code 60.

:::{dropdown} Where the codes live
The codes sit in the analog block BBTOP.
:::

### Code against bandwidth

The figure shows the two-sided bandwidth each code gives, one panel per chip with the others in gray. These are the curves `esp_sdr_rx_set_bandwidth()` interpolates in. They come from upstream's table in `modules/lib/esp-sdr/main/common/rx_bandwidth.h`: approximate full -3 dB widths from median noise spectra (S).

![Six panels of the receive low-pass code against the two-sided bandwidth in MHz, one panel per chip with the other chips in gray. The ESP32-S3 falls from 69 MHz at code 0 to 13 MHz at code 60.](filters-rx-codes.svg)

*A larger code gives a narrower low-pass on every chip: the ESP32-S3's two-sided bandwidth falls from 69 MHz at code 0 to 13 MHz at code 60.*

- ESP32-S3: the PHY's default is about 22 MHz ([ESP32-S3 registers](../dev/registers-esp32s3.md#register-bbtop_r4-bbtop_r5-0x674-0x675)).
- ESP32-C6 and ESP32-C5: the survey of [capture](../../samples/capture/README.rst) clamps to their range ([ESP32-C6 registers](../dev/registers-esp32c6.md#register-bbtop_r4-bbtop_r5-0x674-0x675)).
- ESP32: seven-bit codes. Code 0 is wider than the measured span, so the widest point is code 8.
- ESP32-C5: the range spans two PHY channel modes, mode 0 and mode 1, the PHY's wide path.
- On the C5, above 23 MHz or for the widest setting, `esp_sdr_rx_set_bandwidth()` selects mode 1 with a full channel setup, as upstream does (`lib/esp_sdr/src/esp_sdr_rx.c`).

### Attenuation

The second figure shows how far a line drops below its level in the passband, by its distance from the LO. It plots every chip and setting the sources measured. Each value is {term}`measured` (M).

![Attenuation of the receive low-pass in dB against the distance from the LO in MHz. The ESP32-S31 has one curve per low-pass setting; the ESP32-C6 and ESP32-S3 channel bandwidth modes are bars and bounds.](filters-attenuation.svg)

*The narrower the ESP32-S31's low-pass setting, the sooner a line is cut. At the 13 MHz setting a line 12 MHz out is over 40 dB down. The widest setting stays within some 3 dB out to 25 MHz.*

- ESP32-S31, one curve per low-pass setting: a line at a fixed gain and 80 MS/s (M). AUTO, the PHY's own setting, therefore cuts the outer parts of a 40 or 80 MS/s snapshot.
- ESP32-S31, the widest setting (54 MHz): a line within some 3 dB out to 25 MHz and some 7 dB down at 30, graded M. The [setup](../dev/gain-measurements.md#filter-attenuation-surveys-benches-2026-10-27-and-others) is in the log.
- ESP32-C6 and ESP32-S3: the channel bandwidth modes, [below](#channel-bandwidth-mode).

:::{dropdown} Regenerating the plots
`doc/radio/filters.py` holds the data and draws both plots. Finer measurements go into its tables. With `--check` it exits 1 when a committed SVG differs from what it would write.
:::

### RC calibration

The filter codes follow process spread. The vendor's `get_rc_dout()` measures an on-chip RC time constant in the bias block. Its `rc_cal()` turns the result into the receive filter's base code. The library does not use the calibration. [The S3 register page](../dev/registers-esp32s3.md#register-bias_r5-0x6a5) has the steps and the formula.

:::{dropdown} Bias block
The bias block is analog block 0x6a.
:::

## Channel bandwidth mode

The PHY's channel bandwidth mode selects the analog filters too. `esp_sdr_set_channel_bw()` sets it. It is the second argument of the blob's `set_chanfreq()`.

- The library passes it to the PHY's channel setup. 0, the default, is the 20 MHz configuration the receiver was characterized with.
- Above 2 the call returns `-EINVAL`.
- `probe cbw <0..2>` in [rfprobe](../../tests/bench/rfprobe/README.rst) applies it by retuning.

### ESP32-S3

- cbw 0, the 20 MHz mode, cuts a 36 MHz OFDM frame off (M).
- cbw 2, the 40 MHz mode, passes +-18 MHz within +-3 dB, TX and RX end to end ([Attenuation](#attenuation)). A 36 MHz OFDM frame decodes error free (M).
- There is no 80 MHz mode ([Vendor PHY](../dev/vendor-phy.md#tuning-calls)).
- `apps/link` defaults to `CONFIG_APP_CBW=2`.
- The spectrum edge of a single-carrier signal is a misleading measure of this, since it mixes the TX filter, the RX filter and the pulse shaping. Measure the channel per subcarrier instead (`ofdm rx -v`, [QAM and OFDM](../modem/qam-ofdm.md)).

### ESP32-C6

On the C6 the 20 MHz mode with the widest low-pass passes the whole band. The 40 MHz mode does not. Both were measured in the survey of `apps/pcap`, plotted under [Attenuation](#attenuation):

- 20 MHz mode, widest low-pass: an 802.15.4 sender read within 7 dB of its level at +-15 MHz out to +-35 MHz (M).
- 40 MHz mode: 16 to 21 dB down at +-25 MHz and some 35 dB at +-35 MHz (M). It ignores the low-pass setting.

An earlier run used the 40 MHz mode: the survey's edges, the advertising channels 37 and 39 among them, reached the P4 30 to 50 dB down (M, [bench log](../dev/gain-measurements.md#filter-attenuation-surveys-benches-2026-10-27-and-others)). The gapless run of [osmosdr serial](../../apps/osmosdr/doc/serial.rst) keeps the 20 MHz mode and the widest low-pass too, unless the host set a bandwidth.

## Decimation filter at 40 MS/s

On the S3, `ESP_SDR_RATE_40MSPS` captures go through the radio's digital decimation filter ([Transceiver](transceiver.md#digital-edge)):

- The MER is the same as at 80 MS/s, with half the samples to process (M).
- The filter spreads each symbol by about +-8 samples (M). The OFDM receiver's fine timing handles that ([QAM and OFDM](../modem/qam-ofdm.md)).

:::{dropdown} Enable bit
DUMP_CTRL_REG bit 15 turns the decimation filter on.
:::

## Transmit low-pass filter

The S3's transmit path has two code pairs the vendor PHY calibrates, A and B. As on the receive side, larger is narrower (D: inferred from the vendor's transmit setup).

- `esp_sdr_tx_set_lpf(code_a, code_b)` (experimental) takes 0 to `ESP_SDR_RX_LPF_MAX`, or `ESP_SDR_RX_LPF_AUTO` for the PHY's code per sample. It writes them at once and keeps them across retunes.
- `probe lpf <rx> [txa [txb]]` sets them on the bench.
- [The S3 register page](../dev/registers-esp32s3.md#register-bbtop_r12-bbtop_r13-0x6712-0x6713) says what pair A's codes measured to.
- On the C6 the same registers are probably the transmit pairs, but `esp_sdr_tx_set_lpf()` returns `-ENOTSUP` there.

:::{dropdown} Transmit code registers
Pair A is `0x67:12` and `0x67:13`. Pair B is `0x67:14` and `0x67:15`.
:::

## Aliasing

A complex stream shows a band as wide as its rate ([The radio](index.md)). What lies further out arrives too, at the rate's distance, unless a filter stops it first. Where no digital filter sits before the lower rate, the analog low-pass is the only one.

- **Downsampled rings:** the C5's diagnostic-bus ring and the S31's rings take every n-th sample with no filter before the sampling. Narrow the low-pass for them ([Gapless receive](../samples/rings.md)).
- **S31 snapshots:** what a display shows comes from snapshots, and the analog filter is all that stands before their rate. So the band's image at the input rate's distance arrives at full level.

### ESP32-S31 display snapshots

At 8 MS/s with the LO 2 MHz off, the line at 2400 MHz showed at 2408 and at 2392 as strong as at 2400. The level was -45 dBFS over a floor of -83 (M, [log](../dev/gain-measurements.md#esp32-s31-display-snapshots-bench-date-not-recorded)). The images lie 6 MHz from the LO, inside the filter's narrowest setting. So the MicroPython app's snapshots run at 20 MS/s, the LO 5 MHz below the center, the filter at 13 MHz:

- The filter is what keeps out the band's image, 20 MHz off: a bandwidth set wider lets it in.
- The app's own decimator, `stream_decimate()` in `cmod/esdr_local.c`, leaves the noise floor flat within 2 dB over the band's middle 3/4 and 3 to 5 dB down at its edges (M).
- A signal exactly at the center goes with the snapshot's mean.

The app's settings are in [micropython](../../apps/micropython/README.rst).

## Further reading

- **Use it:** [Gapless receive](../samples/rings.md): rings that take every n-th sample.
- **Go deeper:** [QAM and OFDM](../modem/qam-ofdm.md): measure the channel per subcarrier.
- **Evidence:** [Gain bench](../dev/gain-measurements.md): setups and dates of the attenuation runs.
- **Look up:** [ESP32-S3 registers](../dev/registers-esp32s3.md): the filter code registers and their sources.
- **Look up:** [Vendor PHY](../dev/vendor-phy.md): the tuning calls and channel modes.

<!-- nav-start -->
Previous: [Gain](gain.md) · Up: [The radio](index.md) · Next: [Impairments](impairments.md)
<!-- nav-end -->
