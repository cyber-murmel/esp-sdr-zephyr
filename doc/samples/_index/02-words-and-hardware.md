## Sample word formats

The capture engine writes, and the DAC engine plays, 32-bit words with two 10-bit fields:

| Word | Bits 9:0 | Bits 19:10 | Bits 31:20 | ESP32-S3 evidence | ESP32-C6 evidence |
|---|---|---|---|---|---|
| Receive, in the dump bank | Q (assumed on the C6) | I (assumed on the C6) | S3: unused here; upstream reads 27:20 as gain metadata (unverified). C6: not stated | *measured* `include/esp_sdr/esp_sdr_rx.h:209-225`, bench 2026-10-05; *upstream* `modules/lib/esp-sdr/main/common/ring_capture.c:290, 857` | the same helpers as on the S3 (`include/esp_sdr/esp_sdr_rx.h:209-225`); not checked against a tone |
| Transmit, played by the DAC (engine) | I | Q | 0 | *measured* `include/esp_sdr/esp_sdr_tx.h:83-87` | *measured* bench 2026-10-11 (tone side and image) |

- Each field is 10-bit two's complement, -512 to 511.
- Packed form: IQ8 is bits 19:12 then 9:2 (I then Q; `include/esp_sdr/esp_sdr_rx.h:231-238`).

### Receive orientation

- The orientation was found on the S3 by detuning only the receive LO against a known carrier:
  with I taken from the low field, a tone below the LO showed up above it.
- Upstream's code comments call the low field I
  (`modules/lib/esp-sdr/main/targets/esp32s3/s3_unpack.S:7`, carried into
  `lib/esp_sdr/src/esp_sdr_ring_fir.S:12`).
- Upstream's docs say the raw ring comes out spectrally inverted, so hosts conjugate
  (`modules/lib/esp-sdr/docs/iq-stream.md:32-35`): the same finding from the other side.
- The ring keeps upstream's kernels, filters `j conj(z)` and swaps the outputs
  (`lib/esp_sdr/src/esp_sdr_ring.c:214-216`).

## Hardware that moves samples

Four pieces of hardware move samples between the radio and memory or the CPU. Each gets one
paragraph here; the pages of this part have the details.

### Dump engine

The capture and the DAC playback use the Wi-Fi MAC's undocumented dump engine (layout from
upstream esp-sdr, see `lib/esp_sdr/src/esp_sdr_priv.h`). In one-shot mode it fills a bank with a
burst and stops ([Burst capture](../bursts.md)). In circular mode it writes a ring without a stop
while the CPU follows its write index ([Gapless receive](../rings.md)).

On the DAC side it plays words out of memory once, in a loop, or (C5 and S31) a number of times
([Transmit](../transmit.md)). The register fields are on
[ESP32-S3 registers](../../dev/registers-esp32s3.md) and
[ESP32-C6 registers](../../dev/registers-esp32c6.md).

### IQ estimator

The modem's IQ estimator sums the 80 MHz baseband samples in hardware, and the CPU reads the running
sums and takes their differences. Three paths use it:

- paced receive, for its samples ([Paced streams](../paced.md));
- the C6 trigger, for its power windows ([Triggered snapshots](../bursts.md#triggered-snapshots));
- the C6 gapless ring, to choose what it keeps ([Gapless receive](../rings.md)).

### TX DC value register

The TX DC value register drives the DAC once the vendor tone path has turned the transmit chain on.
The CPU writes it at each sample instant ([Paced streams](../paced.md)). Its word is the transmit
layout above (I in bits 9:0, Q in 19:10), which the S31's replay engine also plays
([Transmit](../transmit.md)).

### Modem diagnostic bus

The modem's diagnostic bus (`MODEM_DIAG`) carries the I and Q fields of the dump word. Looped
through pads into the PARLIO receiver and collected by a GDMA ring, it gives a gapless stream: 4+4
bits at 40 MS/s on the C5, 8+8 bits on the S31 ([Gapless receive](../rings.md)).
