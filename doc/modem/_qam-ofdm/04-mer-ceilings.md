## MER ceilings

The MER (modulation error ratio) a link reaches caps the constellation it can carry. These values are {term}`measured` (M) on two ESP32-S3 boards. The [setup](../../dev/qam-ofdm-measurements.md#setup) is in the log.

| Signal | MER | Grade |
|---|---|---|
| Single carrier QAM, 20 Mbaud, 80 MS/s | about 31.5 dB, with or without attenuation | M |
| OFDM 16 MHz, DAC at 80 MS/s | about 31 dB | M |
| OFDM 16 MHz, DAC at 40 MS/s | 27 dB | M |
| OFDM 22 MHz, DAC at 40 MS/s | 25 dB | M |
| OFDM 26 MHz, DAC at 40 MS/s | 24 dB | M |
| OFDM 30 MHz, DAC at 40 MS/s | 23 dB | M |

- The DAC also runs at 40 MS/s, at about 4 dB less MER than at 80 MS/s.
- The ceiling of about 31 dB, the same with or without attenuation, rules out 1024-QAM and above on a single carrier on these boards.
- It also rules out 256-QAM on OFDM, which would need about 33 dB.
- The transmitter's compression and the receiver's headroom set the working point. [Gain](../../radio/gain.md) covers them.

:::{dropdown} Selecting the 40 MS/s DAC rate
The call is `esp_sdr_tx_loop_begin(ESP_SDR_RATE_40MSPS)`.
:::
