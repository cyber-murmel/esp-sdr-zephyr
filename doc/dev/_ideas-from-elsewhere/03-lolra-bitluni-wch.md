## lolra

Source: https://github.com/cnlohr/lolra (a 1-bit DMA bitstream LoRa transmitter).

**Licence.** lolra's RF files carry cnlohr's own licence (MIT-like with an AI restriction). Take
the ideas only and copy none of that code. `LoRa-SDR-Code.h` and `lorawan_simple.h` are marked MIT,
and the first derives from myriadrf/LoRa-SDR (check that licence before importing).

**Verdict.** Two things, both on the TX side. Its receive side (ADC undersampling and Goertzel per
station) has nothing the repo lacks.

1. **A hard-limited phase bitstream beats the bandpass sigma-delta modulator** for constant
   envelope signals on a 1-bit DMA aliasing path. lolra's bit is `sin(phase of the target RF
   signal at the bit time) > 0`; sampling folds the image to where it belongs. In a simulation it
   puts about 11 dB more power in the channel than the SDM and keeps 36 to 44 dB SNR with pad
   rise and fall skew, where the SDM drops to 8 to 24 dB. It covers LoRa, FSK, GFSK, FM and CW.
   AM, OFDM and anything with an envelope still need the SDM or the R2R ladder.
2. **LoRa symbols as start offsets into one chirp table**, played in quarter-chirp pieces with a
   length trim for fractional samples. That maps onto the descriptor-list plan
   ([DMA chains](../dma-chains.md)) and onto the S3 generator path for native 2.4 GHz LoRa TX.

**Simulation** (LoRa SF7, BW 125 kHz, 80 Mb/s 1-bit, target 868.1 MHz, every rising edge late by
the skew; the SDM is 4th-order bandpass): SNR of the hard limit is 44 dB with no skew, 36 dB at
0.31 ns and 40 dB at 0.94 ns on a single pin, and 44 dB with a pin pair. The SDM is 51 dB with no
skew but 12 dB at 0.31 ns and 17 dB at 0.94 ns on a single pin, 51 dB with a pin pair. At 433.8 MHz
and 0.94 ns the SDM falls to 8 dB against 32 dB.

A hard-limited sine has two edges per alias cycle, so skew changes only its duty cycle. The SDM has
a data-dependent edge count, so skew becomes noise in the channel. A pin pair cancels the skew for
both. The hard limiter's cost is odd harmonics of the alias that fold to known frequencies (859.5
and 876.7 MHz around 868.1 at 80 Mb/s); pick the bit rate so they miss the filter. A SAW or
helical filter is needed either way. At 868 MHz the image is about -20 dBm before pad edge-rate
loss, likely another 10 to 20 dB lower (not modelled).

**Real-time generator.** A 32-bit NCO at word rate: per output word `acc += step; word =
lut[acc >> 24]`, where `lut[p]` holds the 32 bits of `sin(p + 2 pi f_a n / fs) > 0`. Modulation
goes into `step`. A 1 KB table (256 phases, one frequency) gives 41.9 dB SNR against 44.2 dB
exact; 16 KB with 16 frequency bins gives 42.2 dB. At 80 Mb/s that is 2.5 M words a second at about
4 instructions each, real time on any of the chips with DMA doing the shifting. The SDM cannot be
done this way, since its state depends on every bit.

**Native 2.4 GHz LoRa TX.** One up-chirp table, a symbol as a start offset, 4 quarter-chirp copies
a symbol, the conjugate for down-chirps. At 40 MS/s and 812.5 kHz there are 49.23 samples a chip;
carry the fraction across symbols by shortening one piece. Table sizes at 4 B a word: SF7 at
812 kHz 25 KB, SF9 at 1625 kHz 50 KB, SF12 at 1625 kHz about 400 KB (PSRAM). On the C5 and C6 the
offsets could become GDMA descriptors into the table.

**Not worth taking:** APLL harmonic TX (S2 and classic ESP32 only), ADC fs/4 quadrature RX, and
lolra's decoder (there is none). Its MIT LoRa encoder fails at SF 6 and below, SF 11 and above and
with LDRO, so use gr-lora_sdr as the reference for SF 5 to 12.

**Open checks, all on hardware:**

1. A hard-limited stream at 868.1 MHz from C5 PARL_IO or S3 LCD_CAM at 80 Mb/s through a SAW
   filter, received by the badge's SX1262: RSSI and SNR against the SDM stream.
2. A pin pair with `OUT_INV_SEL`: inter-pad skew and whether the cancellation holds.
3. Pad edge-rate loss at 433 and 868 MHz on each chip.

**Applies to:** S3 (LCD_CAM), C5 (PARL_IO), C6 and P4. **Status:** deferred: first the divider
test (cookbook item 1) must show 80 Mb/s works, and the 1-bit DMA path (the DAC note) is not in
the repo. The simulation scripts are not in the repo either.

## bitluni CH570Composite

Source: https://github.com/bitluni/CH570Composite (one commit, a PAL text terminal on a CH570).

**Verdict.** Mostly no. It does not touch the CH570 radio. Its techniques (a timer PWM DAC fed by
DMA, a two-line ping-pong buffer, per-line sync templates) exist here already or are better here.
The `no-tree-loop-distribute-patterns` pragma is already used in the repo
(`lib/ieee802154/ieee154_esp_sdr.c`, `apps/ubertooth/CMakeLists.txt`,
`apps/micropython/cmod/esdr_gl.c`).

**One idea to keep.** The output is pulse-width coded, so every sample has exactly one pulse. Pad
rise and fall mismatch then becomes a constant DC offset, not data-dependent noise, which is what
limits a 1-bit sigma-delta stream. Quantization is coarser but can be noise-shaped across frames
(error feedback on the duty value, as in class D audio). Simulation at 80 Mb/s, a 149 kHz tone at
-7 dBFS, 0.1 ns resolution, each high run lengthened by the skew:

| Bitstream | SNR in 200 kHz, ideal | 0.3 ns skew | 1.0 ns skew | SNR in 1 MHz, ideal and 1.0 ns |
| --- | --- | --- | --- | --- |
| 2nd-order SDM | 96.5 dB | 55.1 dB | 44.7 dB | 59.5 and 34.1 dB |
| Noise-shaped PWM, 8-bit frames (10 MHz; plain PWM gets only 32.6 dB) | 64.9 dB | 64.9 dB | 64.9 dB | 33.6 and 33.6 dB |

- In a narrow band (200 kHz: beacons, test tones) noise-shaped PWM keeps 61 to 65 dB whatever the
  edge mismatch, 6 to 20 dB better than the SDM with real pads. In a wide band (1 MHz and up) the
  SDM still wins.
- It is a baseband or low-IF format only: strong lines at multiples of 5 or 10 MHz. Clamp the duty
  to 1..L-1 or the frame loses its pulse.
- It needs no new peripheral: the same DMA bitstream path with another encoder, cheaper than an SDM.
- Hardware check to add: SNR of both streams on a real pad, with and without a retiming flip-flop.

Smaller point: the board is a one-dollar PAL test source for 13 cm ATV work.

**Status:** deferred: waits for the same 1-bit DMA path as lolra. The simulation script is not in
the repo; the table is its summary.

## WCH CH570 radio

Sources: https://github.com/openwch/ch570 (datasheet CH572DS1 and the EVT SDK),
https://www.mikrocontroller.net/attachment/670693/CH572DS1_en.PDF,
https://github.com/cnlohr/ch32fun/blob/master/extralibs/iSLER.h,
https://github.com/ch32-rs/wchble, https://github.com/ArcaneNibble/project-nanjing,
https://docs.zephyrproject.org/latest/boards/muselab/nano_ch57x/doc/index.html,
https://www.cnx-software.com/2025/03/15/10-cents-wch-ch570-ch572-risc-v-mcu-features-2-4ghz-wireless-bluetooth-le-5-0-usb-2-0/.
The review used a disassembly of the vendor RF library. Nothing was tested on silicon.

**Verdict.** Not an SDR platform: a GFSK packet radio at 1 and 2 Mbit/s, with no known I/Q, raw ADC
or continuous RSSI path, 12 KB SRAM and full-speed USB. It falls short of the ESP32 parts on every
SDR axis. It is still interesting as a 10-cent companion node: a GFSK beacon or packet sniffer, a CW
test source at any frequency in the band (244 Hz steps), and a target for open register-level
drivers.

Both parts: QingKe V3C RV32IMBC up to 100 MHz, 12 KB SRAM, 256 KB flash, USB FS, UART, SPI, I2C,
AES-128. The CH572 adds BLE 5.0 broadcaster and peripheral roles.

- **Documentation.** The datasheet gives only base addresses: radio DMA 0x4000C000, BB 0x4000C100,
  LLE 0x4000C200, RFEND 0x4000D000 (not in the datasheet). The vendor library `libCH57xRF.a` is
  closed but not stripped, so the globals are named. Its licence restricts use to WCH parts, so an
  open driver avoids redistributing it.
- **Frequency.** The kHz path programs RFEND+0x44 directly: an integer N of a 64 MHz reference and
  an 18-bit fraction, so the step is 64 MHz / 2^18 = 244 Hz. In RX the library subtracts 1 or 2 MHz,
  so the receiver is low-IF. Whether the VCO locks outside 2400 to 2483.5 MHz is unknown.
- **Transmitter and raw data.** TX calibration measures a coarse VCO bank and a modulation gain: a
  directly modulated VCO, so FSK only (index 0.5, 0.375, 0.3125 or 0.25). There is an IF ADC but no
  known readout; RSSI is one byte a packet. A noise-packet scan could give a slow biased energy
  scan **(check)**.
- **Open work.** ch32fun `iSLER.h` is a blob-free driver and the best start. Zephyr has the
  `nano_ch57x` boards but no radio driver for any CH5xx part, and 12 KB is too small for a Zephyr
  BLE stack: the realistic shape is a small out-of-tree raw packet driver.
- **Where it fits:** a test signal source (CW in 244 Hz steps, GFSK beacons with known framing,
  whitening off for steady tones), ranging and TDoA beacons (five 2 MHz timers, 0.5 us), and a
  packet front end for nRF24-style and BLE advertising traffic. Not a wideband receiver.
- **Open questions for a bench:** PLL range outside the band, retune time, a live RSSI register,
  any ADC readout, on-air compatibility with nRF24L01+.
- **Update.** An early prototype (`cnlohr/ch570_inram_advertiser`, no licence file) adds three
  test-source points: reload the whole program into SRAM over the debug port, whitening off (BB
  CTRL_CFG bit 6) turns packets into known 1 Mb/s FSK patterns, and TX power is BB CTRL_TX[30:24].

**Status:** deferred: no CH570 board.
