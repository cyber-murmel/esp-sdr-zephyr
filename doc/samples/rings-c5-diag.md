# ESP32-C5 diagnostic-bus ring

<!-- nav-start -->
Previous: [ESP32-S31 dump-engine ring](rings-s31-dump.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md)
<!-- nav-end -->

This page is one of the rings of [Gapless receive](rings.md); the others are [ESP32-S3 ring](rings-s3.md), [ESP32-C6 gapless 80 MS/s](rings-c6.md), [ESP32-S31 dump-engine ring](rings-s31-dump.md) and [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md).

`ESP_SDR_DIAG` (`esp_sdr_diag.h`, `CONFIG_ESP_SDR_DIAG`) streams 40 MS/s gapless. The method
is ESPsoup's (github.com/pit711/espsoup-firmware), itself after ESP-SDR's S31 streaming and <!-- term-ok -->
Twotoz/C5VRX. Every piece below was measured.

## Free-running engine

- The dump engine runs free: source 15, rate index 0, count `0x1ffff`.
- The counter is 17 bits, and counts above 65535 never reach DONE, so it never stops.
- It is started with RUN and a trigger pulse. Then the SRAM usage register is written back, so that
  the CPU owns block 1 again.
- The engine writes nothing into the block afterwards, but the diagnostic bus keeps carrying the
  dump word.

## Lanes through the GPIO matrix

- `MODEM_DIAG[9:0]` (signal index 106 + lane) is the Q field of the dump word and `[19:10]` the I
  field, as in the capture's words.
- Eight lanes, a window of 4 bits of each (`lsb` to `lsb + 3` and `10 + lsb` to `10 + lsb + 3`),
  go through the GPIO matrix to eight pads and straight back into `PARL_RX_DATA0..7` (signal
  index 48).
- The pads have output enabled by `esp_rom_gpio_connect_out_signal()` and input enabled. No wire is
  needed.
- The pads really toggle at up to 40 MHz, so nothing may be connected to GPIO 0, 1, 3, 4, 5, 7, 10
  and 23 (ESPsoup's pads). The board files here use none of them; the C5-Zero's schematic was not
  checked.

## PARLIO sampling

- PARLIO RX takes PLL_F240M / 6 = 40 MHz, 8 bits wide, rising edge, LSB first, with a soft
  delimiter and EOF at the ring length.
- It takes every second sample of the 80 MS/s bus, as a Q nibble (bits 3:0) and an I nibble
  (bits 7:4) per byte.
- The lane order was settled against the 10-bit capture: I + jQ gives a tone at +f, as the capture
  does.
- There is no filter before the sampling: narrow the low-pass to 20 MHz or less
  ([Filters](../radio/filters.md)).

## GDMA ring

- A GDMA RX channel (AHB, channel 0, trigger 9, owner check off) runs over a circular ring of 16
  descriptors of 3584 bytes (the length field holds 4095 at most).
- The ring sits in the lower half of block 1 (57344 bytes at 0x40820000).
- The hardware writes the received length back into every finished descriptor. The interrupt walks
  the ring from the last one seen and clears the length, so interrupts that merge lose nothing.
- The last 8 KiB of that half hold the descriptors and the consumer's buffers. The `osmosdr_serial`
  image has 144 bytes of RAM margin without the mode.

## Level and clipping

- The nibble window needs the level: a signal that exceeds `8 << lsb` counts wraps.
- At RX gain 60 on a hot link the front end clips and every window is useless.
- From index 48 up the C5 clips a tone that sits 10 dB below full scale at index 40.

## Ablation

With a tone from the C6 present:

- Only the lane word matters: `0x600a9018` = lanes 24 to 27 with bit 24 set. Without bit 24, or
  with other lane numbers, the bus carries no I/Q.
- The I/Q stays with RUN cleared after the start, with source 0 or 3 instead of 15, with either
  clock force (`0x600a9c04`, `0x600a0800` bit 2) cleared, or with `0x600a901c` zeroed.
- The selector pair `0x600a9404`/`0x600a9408` reads 0 on the working path.

## Measured

- 40 MB/s for 40 s, 0 skipped blocks, +0.15 ppm against the system timer. A byte lost per ring
  wrap would show as -17 ppm.
- box16 (a boxcar of 16, SWAR on four words) and a third-order CIC cost 4.1 to 4.4 CPU cycles per
  byte at 240 MHz (budget 6.0); with the USB service of `osmosdr_serial`, 5.7.
- `osmosdr_serial`'s 250 kS/s stream ran 60 s with no index jump.
- `tests/regression/stream_gapless` runs both receive paths against a C6 transmitter.
- How the USB-Serial-JTAG FIFO must be served to carry the stream is in
  [Host transports](transports.md#usb-serial-jtag).

<!-- nav-start -->
Previous: [ESP32-S31 dump-engine ring](rings-s31-dump.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md)
<!-- nav-end -->
