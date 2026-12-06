### Stream rates

Average rate of samples of an [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) stream, each
run 4 to 14 s at the desk with all blocks whole (M). The headline is also in
[Rate measurements](../../dev/rate-measurements.md#mch2022-badge):

| Stream | Plain, 2 Mbaud | Framed, 2 Mbaud | Framed, 5 Mbaud | Framed, FPGA |
|---|---|---|---|---|
| 2 MS/s, today | 89.1 kS/s | not given | 178.9 kS/s | 449.6 kS/s |
| 2 MS/s, before the snapshot cuts | 46.4 kS/s | 82.2 kS/s | 157.8 kS/s | 449.6 kS/s |
| 1 MS/s, before the cuts | 44.8 kS/s | 77.7 kS/s | 139.7 kS/s | 415.8 kS/s |
| 500 kS/s, before the cuts | 22.8 kS/s | 70.4 kS/s | 113.6 kS/s | 236.0 kS/s |
| 250 kS/s, before the cuts | 11.5 kS/s | 59.1 kS/s | 82.6 kS/s | 126.1 kS/s |
| 125 kS/s, before the cuts | not measured (a single failed start, see [A failed start](#a-failed-start)) | 44.7 kS/s | 53.0 kS/s | 64.8 kS/s |

- The FPGA's column is through SoapySDR.
- The "before" rows were measured before the snapshot cycle got shorter
  ([Snapshot timing on the ESP32](#snapshot-timing-on-the-esp32)). Today's values are given for the
  2 MS/s row only, for the plain and the 5 Mbaud columns.

#### Through the FPGA

- At 2 MS/s through the FPGA, 450 kS/s, some 900 kB/s, which is USB's limit: the ESP32 could give
  670 kS/s.
- A minute through SoapySDR: 443 kS/s, none dropped.
- A minute with every frame checked: no bad or lost frame, no framing error, the ready line never
  low.
- Disputed: another figure for the fast line, with the link bitstream, about 700 kB/s of osmosdr serial's
  blocks, where the UART takes 300. It disagrees with the 450 kS/s, some 900 kB/s, measured above
  ([the disagreement](../../dev/rate-measurements.md#conflicting-figures)).

### Snapshot timing on the ESP32

Below 2 MS/s the ESP32 sets the pace. What a snapshot takes (16380 samples at 16 MS/s, in
microseconds, M):

| | 2 MS/s | 1 MS/s | 500 kS/s | 125 kS/s |
|---|---|---|---|---|
| capture (the engine, no CPU) | 1022 | 1024 | 1023 | 1017 |
| CIC | 1720 | 1270 | 1043 | 869 |
| samples into a block | 283 | 142 | 72 | 19 |
| COBS and CRC, while the capture runs | 627 | 318 | 161 | 42 |
| SPI, by DMA, while the rest runs | 871 | 455 | 250 | 95 |

- So a snapshot is capture, CIC and packing in a row, as long as encoding fits inside the capture.
- The CIC costs 12 cycles an input and 105 an output of its 240 MHz. The outputs' share is register
  pressure: it has six integrators and six comb states.
- The CIC is the next thing to go after, or the second core.

#### Snapshot time cuts

History: it was 5.9 ms a snapshot at 2 MS/s before these changes, each measured (M) with cycle
counters on the badge:

- The ESP32's SPI driver spun through every transfer: its interrupt mode set the interrupt flag
  itself and did the whole transfer inside the handler, 860 us with the CPU stopped. It now starts
  a transfer and goes on at the hardware's interrupt.
- A 64-bit multiply per CIC output went to libgcc (now `mulsh`, the result the same for every
  factor).
- A function call per sample into the block: 117 cycles a sample, now 33.
- CRC-32 by the nibble (now the ROM's, by the byte) and COBS through memory (now in registers).
- A frame encoded anew for every look at the credit (twice a snapshot at the top rate).
- A snapshot's last 4 samples as a frame of their own (snapshots are whole blocks now).
- SoapySDR reading one transfer at a time, which left USB idle for a tenth of its time (now 4
  queued, and decoding in a thread of its own).

#### The SPI write beside the capture

- The SPI write now runs while the next capture does, both by DMA into or out of internal RAM.
- A tone through the chain (the WHY badge's C6, 900 kHz off) would show a lost word as a phase step
  of 0.35 rad inside a snapshot. It shows the same as with the write spinning, no overlap.
- The largest step in a snapshot is 0.45 rad median, 0.54 at most in 5000 snapshots (its transmitter's
  own sidebands). With one word's step added in software, the same snapshots show 0.56 and up in 95 %
  of them.

## Checks and open points

### A failed start

- One start of the plain transport failed once with `SET_FREQ: Invalid argument`, right after a
  250 kS/s run.
- 46 later starts did not fail, 16 of them in that same order.
- 30 before and 30 after the idle sleep went from 1 ms (200 bytes at 2 Mbaud, against
  the ESP32's FIFO of 128) to 100 us, so that change is reasoned, not proven.

### Checked by hand

- Every button with SELECT and the joystick as the ESP32 reads them (twice).
- The launcher by joystick after a cold start.
- The backlight's steps.
- The IR LED in a phone's camera.

### Checked by test

- `integration.zsdr_fpga` passes (4 of 4) through this firmware. <!-- term-ok -->
- The FPGA's bitstream loaded at 240 of 240 resets of the ESP32 under that test's image.
- It loaded at 24 of 24 under MicroPython (12 resets, 12 reboots of the RP2040).

### Not checked

For want of hardware:

- WS2812: no LEDs on the badge's SAO port.
- The FPGA's UART loopback: it needs a bitstream that talks.
