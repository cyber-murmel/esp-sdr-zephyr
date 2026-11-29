## Measurements on the ESP32-S3

Measured with the test's bench, in cycles per input sample; 15 are available per CPU at 16 MS/s:

| Path | Ring CPU | Channelizer CPU |
|---|---|---|
| 8 x 2 MHz at 2 MS/s (BLE, both CPUs) | 11.5 (unpack 3.0, branch sums 7.1, history 1.1) | 11.6 (kernels 5.7, channels 3.5, gate) |
| 3 x 5 MHz at 4 MS/s (802.15.4, decimators) | 6.5 (copy, power) | 56 (13.7 per channel: mixer and 32-tap FIR on the vector unit) |

- **BLE grid.** It runs in real time on average. On the air with the gates on, a few percent of
  the ring captures still end in an overrun: the channelizer falls up to 620 µs behind the sink, against
  416 µs of hand-over ring, from a single long event on CPU 0 that is still being hunted.
- **Gapless mode.** With both gates off and all eight channels streaming into PSRAM it needs
  about 25 to 33 cycles per sample, so gapless mode is a debugging mode.
- **Decimator bank.** Three 802.15.4 channels at 4 MS/s cost 3.8 times its budget: it needs part
  of its work on the ring's CPU, or fewer taps.

