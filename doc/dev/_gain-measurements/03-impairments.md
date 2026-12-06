## DC offset and noise floor at the LO, bench 2026-10-14

Setup: the S3's stream on 2430 MHz, measured with the Ubertooth app on a XIAO ESP32-S3 (A4CB8FD1C700): `ubt rx floor`, Hann window, 256 points, dBFS per bin of a full scale tone, ambient signals present. The table is the page's data for [DC offset](../../radio/impairments.md#at-the-lo).

| Gain index | Floor | DC spur | In-channel (+0.5 to +1.5 MHz) | Mean I / Q (LSB, full scale 8192) |
|---|---|---|---|---|
| AGC | -46.7 | -37.5 | -43.8 | -127 / -256 |
| 0 | -72.8 | -60.9 | -73.0 | -3 / -18 |
| 20 | -70.5 | -59.6 | -70.8 | 21 / 3 |
| 40 | -62.3 | -44.2 | -61.5 | -39 / 30 |
| 60 | -57.3 | -57.8 | -57.6 | 6 / 1 |
| 82 | -40.4 | -34.0 | -39.6 | -235 / -360 |

On a busy channel (2426 MHz, BLE advertising channel 38) the in-channel band stood 7 dB above the floor.

## ESP32-S31 transmit spurs, benches (dates not recorded)

Setups of the table on [Impairments](../../radio/impairments.md#transmit-per-chip):

- The paced path was run with a 31.25 kHz tone at 8000 of 32767, at every rate, factor and level.
- The loop transmit spectrum is the same at 80, 40 and 20 MS/s, and a tone at -1 MHz lands at -1 MHz.
- Amplitude 100 is -19 dBFS on the XIAO at gain 10, and about 5.5 dB more at 200.
- The S31 figures were heard on a XIAO ESP32-S3 a few cm from the VIEWE board.

## Crystal harmonics and clock offset, benches (dates not recorded)

- The S31 crystal's harmonics land within a few kHz of where they belong from 2280 to 2800 MHz.
- The S31's carriers, 2420 to 2700 MHz, arrived all 21 ppm low, as heard on a XIAO ESP32-S3 a few cm from the VIEWE board. The source says "against that board's crystal" without naming which of the two boards.
- Two XIAO ESP32S3 boards differ by about 19 to 21 kHz at 2412 MHz (about 8 ppm); the sample clocks differ by the same ratio.

## Display panel and PSRAM clock, VIEWE board (dates not recorded)

The board takes the pixel clock from the audio PLL (APLL) at 25.1 MHz (`clock-source = "apll"`), which leaves the APLL's own setting a fraction. Its sigma-delta noise takes the clock's multiples down to the floor; what it does past 250 kHz was not measured. With the panel running, the floor sits some 2 to 4 dB up under the AGC. The text on [Impairments](../../radio/impairments.md#display-panel-and-psram-clock) says what to do.

### Pixel clock source

dBFS over 250 kHz at a fixed gain of 48, the clocks interleaved, two to three rounds each (`tmp/s31/viewe/f22.out` to `f24.out`):

| Pixel clock | Its multiples (2350, 2375 MHz) | Between them (2337 to 2512 MHz) |
|---|---|---|
| PLL_F160M, 25 MHz (160 / 3.2 / 2) | lines, -52 and -55 | -64 to -67 |
| APLL, exactly 25 MHz (no fraction) | humps of -59 and -61, some +-0.4 MHz wide | -65 to -66 |
| APLL with a fraction (25.1 MHz, and four others) | the floor, -62 to -65 | 0 to 3 dB higher |

- From PLL_F160M the fractional divider's pattern adds weaker lines every 5 MHz (2355 MHz: -68); from the APLL there are none.
- Under the AGC, PLL_F160M's 2350 MHz line read -37, the APLL's window -58.
- Moving the clock at each tuning would add nothing to the APLL's fraction: any move needs one.

### Pad drive strength

The panel's 22 pads run at the weakest drive (`drive-strength = <5>` in the board's pinctrl), the picture unchanged. Measured from PLL_F160M, three interleaved rounds each; lines at gain 48, under the AGC in brackets:

| Panel's pads | 2350 MHz | 2375 MHz | 2355 MHz | Floor, gain 48 | Floor, AGC |
|---|---|---|---|---|---|
| Default drive (20 mA) | -47 (-28) | -48 (-29) | -60 | -58 to -66 | -46 to -47 |
| Weakest drive (5 mA) | -52 (-39) | -55 (-46) | -68 | -64 to -67 | -54 to -57 |
| Controller stopped | under -85 (-79) | under -85 (-80) | | -67 to -69 | -56 to -62 |

With the DMA stopped and the clocks running (PLL_F160M, default drive) the floor came back 0 to 5 dB and the pixel clock's lines stayed.

### PSRAM clock lines

- With the PSRAM at 200 MHz, the lines at 2400 and 2600 MHz (-46 to -52 and -57) do not follow the pixel clock. They drop 10 to 12 dB when the panel's DMA stops: they are the PSRAM's bus clock under the panel's reads.
- With the PSRAM at 250 MHz, the board's clock, they move to its multiples, 2250, 2500 and 2750 MHz, and grow with the panel's reads from it.
- 2400 MHz is also the crystal's 60th harmonic.

### Stopping the controller

Stopping the controller for every snapshot, at a frame's start, and restarting it after gave back up to 3.5 dB of floor (0 to 3.5 between 2337 and 2687 MHz) and took 2400 and 2600 MHz down 6 to 7 dB. But the panel glitched and faded in and out while it ran: not usable.

### Snapshots in the vertical blanking

The board's vertical back porch is 32 lines, the vendor's 8. With the VSYNC pulse that gives 1.18 ms from the wait's return to the first line, room for a snapshot at 20 MS/s. The panel runs at 58.5 Hz. The panel's DMA is idle in the blanking; its clocks are not. The wait is `display_esp32_lcd_rgb_wait_blanking()`, just before the capture in `cmod/esdr_local.c`.

With the PSRAM at 200 MHz:

| dBFS, gain 48 | Snapshots anywhere | In the blanking |
|---|---|---|
| 2400 MHz, the line's bin | -48 to -56 | -54 to -57, the chip's own line |
| 2600 MHz, the line's bin | -56 to -60 | -64 to -80, varying between runs |
| 2800 MHz, the line's bin | -56 to -66 | -69 to -71 |
| 2200 MHz, in a 20 MS/s snapshot at 2205 | -46 to -47 | -72 to -75 |
| Floor between lines, 250 kHz | -63 to -67 | the same, within 1 dB |

With the PSRAM at 250 MHz: each line 5 MHz from the center of a 20 MS/s snapshot, the floor 3 MHz from the line in brackets:

| dBFS, gain 48 | Snapshots anywhere | In the blanking |
|---|---|---|
| 2250 MHz | -50.9 (-68) | -77.7 (-76) |
| 2500 MHz | -59.9 (-75) | -72.7 (-80) |
| 2750 MHz | -63.5 (-76) | -75.6 (-83) |
| 2200, 2600, 2800 MHz | -69, -65, -75 | -67, -68, -74: no longer the panel's |
| 2400 MHz | -53 | -54, the chip's own line |

- Near those lines the wait allows one snapshot a frame: at 250 kS/s 177 reads in 3 s against 1063 (with the PSRAM at 250 MHz, 176 at 2500 MHz, 1075 to 1079 at 2337 and 2600 MHz).
- Elsewhere snapshots run as before.
- `apps/osmosdr` on the ESP32-S31 has no panel running.

## ADC clipping in the Ubertooth simulator, bench 2026-11-12, night

Setup: the Ubertooth demodulator ([GFSK and Bluetooth LE](../../modem/gfsk.md)) in its simulator, and, for the board check, a XIAO ESP32-S3 reading the host's Bluetooth adapter. The results are on [Impairments](../../radio/impairments.md#adc-clipping-products).
