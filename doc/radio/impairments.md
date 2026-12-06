# Impairments

<!-- nav-start -->
Previous: [Filters](filters.md) · Up: [The radio](index.md) · Next: [Crystal calibration](crystal-calibration.md)
<!-- nav-end -->

This page lists what the direct conversion front end, the boards and the shared crystal add to the samples, chip by chip, and the cures. It builds on [The radio](index.md) and points to [Tuning](tuning.md) and [Gain](gain.md) for the cures that live there.

## DC offset

The receiver puts a DC offset at the LO ([Radio concepts](concepts.md#direct-conversion)). It changes with the gain index, with the LO and, under the AGC, from boot to boot.

### At the LO

On the S3's stream at 2430 MHz the DC spur stood at -60.9 dBFS at gain index 0 and at -34.0 at index 82. Under the AGC it read -37.5 (all {term}`measured`, M; the [bench table](../dev/gain-measurements.md#dc-offset-and-noise-floor-at-the-lo-bench-2026-10-14) has the floor, the in-channel band and the mean I/Q per index). The [capture](../../samples/capture/README.rst) app's sample output shows the DC offset at 1900 MHz, through the 5/6 divider.

### ESP32-C5

- With a forced index up to 60 the DC stays within about 10 of 512 (M).
- At 65 to 77 it reaches 20 to 50, and at 5500 MHz with index 77 it reaches 78 (M).
- Under the AGC, `ESP_SDR_RX_GAIN_AUTO`, it measured +8 to +230 on I at 2412 MHz, varying from boot to boot (M).
- So force a gain for measurements.

### ESP32-S31

- `esp_sdr_rx_dc_calibrate()` and the ring's `dc_correct` move the two baseband DC DACs, whose effect on I/Q is measured each time, down to about half an 8-bit step.
- Any gain change, retune or ring start undoes it: the ring's phase check passes through gain 0.

### Servos

The library and the apps take the DC off in several places:

- **Paced streams, C6 and C5:** `CONFIG_ESP_SDR_RX_DC_REMOVE`, default y, makes `esp_sdr_rx_paced_start()` measure the receive chain's DC with the IQ estimator ([Paced streams](../samples/paced.md)) and take it off every sample. Without it the DC stands some 45 dB over the noise floor at the stream's center.
- **S31 rings:** the DC servo of the rings is in [Gapless receive](../samples/rings.md). [osmosdr](../../apps/osmosdr/doc/s31.rst) runs it at each start at a fixed gain (not under automatic gain), and [rfprobe](../../tests/bench/rfprobe/README.rst) has `probe dc`.
- **Offset tuning:** the apps that need a clean channel keep the LO off it ([Tuning](tuning.md#lo-placement)).

:::{dropdown} Servo limits
The estimator takes 32768 inputs, 2.5 ms with the settling. The Kconfig help of the option is in `lib/esp_sdr/Kconfig`.
:::

## LO leakage and image

### Receive

The LO leakage lands at 0 Hz with the DC ([Radio concepts](concepts.md#direct-conversion)). The cure is to tune the LO off the channel ([Tuning](tuning.md#lo-placement)). Without offset tuning, as in [osmosdr serial](../../apps/osmosdr/doc/serial.rst), the leakage stays at the center.

### Transmit per chip

A transmitter shows its LO leakage at the LO and an I/Q image at -f for a tone at +f.

| Chip | Path | I/Q image | LO leakage | Third order | Grade |
|---|---|---|---|---|---|
| ESP32-S31 | TX DC value, paced; a 31.25 kHz tone at 8000 of 32767 | -25 dBc at every rate, factor and level | -43 to -54 dBc | -46 to -57 dBc | M |
| ESP32-S31 | dump engine, loop transmit | -25 dBc, as on the paced path | -40 dBc | | M |
| ESP32-C5 | tone | [Gain](gain.md#transmitter-compression) | | [Gain](gain.md#transmitter-compression) | M |
| ESP32-S3 | `apps/osmosdr` transmit | not measured here; see [osmosdr](../../apps/osmosdr/README.rst) ("Measured") | not measured here; see [osmosdr](../../apps/osmosdr/README.rst) ("Measured") | | S |
| ESP32-C6 | dump engine (not used by the library) | DUMP_DAC_TRIG_REG on [ESP32-C6 registers](../dev/registers-esp32c6.md#register-dump_dac_trig_reg-0x600a900c) | | | |

- On the S31's paced path no TX I/Q correction acts, so the image is the largest spur from x2 interpolation on. The images of the interpolation itself are in [Paced streams](../samples/paced.md).
- The S31's loop transmit spectrum is the same at 80, 40 and 20 MS/s, and a tone at -1 MHz lands at -1 MHz (M). Amplitude 100 is -19 dBFS on the XIAO at gain 10, and about 5.5 dB more at 200 (M). The [bench log](../dev/gain-measurements.md#esp32-s31-transmit-spurs-benches-dates-not-recorded) has the setups.

## Spurs

### Crystal harmonics

- The S31 crystal's harmonics land within a few kHz of where they belong from 2280 to 2800 MHz (M).
- On the VIEWE board, 2400 MHz is the crystal's 60th harmonic: -55 dBFS with the panel stopped (M).

### Display panel and PSRAM clock

The VIEWE board's panel is in the receiver's band. The board takes the pixel clock from the audio PLL (APLL) at 25.1 MHz, which leaves the APLL's own setting a fraction. Its sigma-delta noise takes the clock's multiples down to the floor, so they do not show as lines (M). With the panel running, the floor sits some 2 to 4 dB up under the AGC (M). What the noise does past 250 kHz was not measured.

- **Pad drive:** the panel's 22 pads run at the weakest drive. That took the lines down by 5 to 8 dB at gain 48 and 11 to 17 dB under the AGC (M).
- **PSRAM clock:** at 200 MHz the lines at 2400 and 2600 MHz are the PSRAM's bus clock under the panel's reads. At 250 MHz they move to its multiples, 2250, 2500 and 2750 MHz (M). 2400 MHz is also the crystal's 60th harmonic, see [Crystal harmonics](#crystal-harmonics).
- **Stopping the controller:** stopping it for every snapshot took 2400 and 2600 MHz down 6 to 7 dB, but the panel glitched: not usable (M).
- **Snapshots in the blanking:** `apps/micropython` waits for the panel's vertical blanking when a multiple of the PSRAM's clock (`CONFIG_SPIRAM_SPEED`) is in or near the snapshot's band or in its image. The panel's DMA is idle there.
- At 200 MHz the line at 2200 MHz drops from -46 and -47 to -72 and -75 dBFS. At 250 MHz the line at 2250 MHz drops from -50.9 to -77.7 dBFS (M).
- The line at 2400 MHz does not drop, and the clocks keep running in the blanking.
- Near those lines the wait allows one snapshot a frame. Elsewhere snapshots run as before.
- `esdr.panel_quiet(False)` turns the wait off until the next app.
- `apps/osmosdr` on the ESP32-S31 has no panel running.

The [bench log](../dev/gain-measurements.md#display-panel-and-psram-clock-viewe-board-dates-not-recorded) has the tables of the pixel clock source, the pad drive, the PSRAM clock and the blanking.

## ADC clipping products

A signal past the ADC's full scale clips I/Q apart, each limited on its own. The clipped signal then carries products of its phase: the phase times -3, 5, -7 and so on. At a quarter of the ADC's rate these products land on the channel itself.

The Ubertooth demodulator shows what that costs, in its simulator ([GFSK and Bluetooth LE](../modem/gfsk.md) has the demodulator; M, [setup](../dev/gain-measurements.md#adc-clipping-in-the-ubertooth-simulator-bench-2026-11-12-night)):

- With the channel at DC, where the sum of 4 takes the strongest product, the deviation comes out mirrored and tripled, only 10 dB down.
- With the channel at +1 MHz the products reached it through the ring's sums at 3 and 5 MHz, 10 to 13 dB further down.
- A packet driving the ADC 6 dB past full scale comes through either way (30 dB SNR, behind the squelch).
- 8, 10 and 12 dB past it, the channel at DC loses 5, 19 and 27 % of them (right behind a weak packet 1, 52 and 92 %), +1 MHz none.
- On the board the host's Bluetooth adapter reads 18 to 22 dB below full scale at gain 40. So it is near full scale at 60, 21 steps of about 1 dB up. The RSSI reads -65 to -68.

The clip guard steps the gain down for such sources ([Gain](gain.md#clip-guard)).

## Clock offset between boards

The LO and the sample clock share one crystal, so two boards differ in both by the same ratio:

- Two XIAO ESP32S3 boards differ by about 19 to 21 kHz at 2412 MHz, about 8 ppm. The sample clocks differ by the same ratio (M).
- The S31's carriers, 2420 to 2700 MHz, arrived all 21 ppm low (M).
- The app READMEs give the offsets of their own bench pairs: [osmosdr](../../apps/osmosdr/README.rst), [link](../../apps/link/README.rst) and [micropython](../../apps/micropython/README.rst).

How the link receivers follow the offset within a frame is in [QAM and OFDM](../modem/qam-ofdm.md). [Crystal calibration](crystal-calibration.md) measures a board's crystal and corrects it.

## Phase noise

Phase noise over one loop transmit period makes the copies of a loop-transmitted frame differ in phase. [QAM and OFDM](../modem/qam-ofdm.md) ("Loop-transmitted frames") shows how its receivers decode such frames.

## Further reading

- **Go deeper:** [Tuning](tuning.md): where to put the LO.
- **Evidence:** [Gain bench](../dev/gain-measurements.md): the DC table, the spur setups and the panel tables.
- **Look up:** [ESP32-C6 registers](../dev/registers-esp32c6.md): the dump engine's registers.

<!-- nav-start -->
Previous: [Filters](filters.md) · Up: [The radio](index.md) · Next: [Crystal calibration](crystal-calibration.md)
<!-- nav-end -->
