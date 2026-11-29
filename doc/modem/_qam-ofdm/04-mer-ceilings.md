## MER ceilings

The MER (modulation error ratio) a link reaches caps the constellation it can carry. Measured on
the ESP32-S3 boards above:

| Signal | MER |
|---|---|
| Single carrier QAM, 20 Mbaud, 80 MS/s | about 31.5 dB, with or without attenuation |
| OFDM 16 MHz, DAC at 80 MS/s | about 31 dB |
| OFDM, DAC at 40 MS/s, 16 / 22 / 26 / 30 MHz | 27 / 25 / 24 / 23 dB |

- The DAC also runs at 40 MS/s (`esp_sdr_tx_loop_begin(ESP_SDR_RATE_40MSPS)`), at about 4 dB less
  MER than 80 MS/s.
- The ceiling of about 31 dB, the same with or without attenuation, rules out 1024-QAM and above
  on a single carrier on these boards.
- It also rules out 256-QAM on OFDM, which would need about 33 dB.
- The transmitter's compression and the receiver's headroom, which set the working point, are in
  [Gain](../../radio/gain.md).

