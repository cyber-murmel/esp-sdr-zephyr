:::{tab-item} Triggered snapshot

A {term}`triggered snapshot` is cut from a ring around a trigger (`ESDR_MODE_TRIGGER`).

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | TBD: [Operating modes](../../samples/modes.md) lists it, no page describes a trigger on this chip | TBD | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | N/A: no trigger path | N/A | N/A | N/A | N/A | N/A | N/A |
| ESP32-C5 | N/A: no trigger path | N/A | N/A | N/A | N/A | N/A | N/A |
| ESP32-C6 | 80 MS/s, 16320 samples a snapshot / 0.85 MS/s (D) [details](#cmp-acq-trig-esp32-c6) | 10+10 (S, assumed) [Sample word formats](../../samples/index.md#sample-word-formats) | N/A: the C6 has no snapshot play | N/A | TBD | TBD | TBD |
| ESP32-C6 behind P4 (WHY2025) | 5.6 a second, so 91 kS/s (D) [details](#cmp-acq-trig-esp32-c6-p4) | as the C6 | N/A: the C6 has no snapshot play | N/A | TBD | TBD | TBD |
| ESP32-S31 | N/A: no trigger path | N/A | N/A | N/A | N/A | N/A | N/A |

**Details**

(cmp-acq-trig-esp32-c6)=
**ESP32-C6**

- Receive: `esp_sdr_trig`: 80 MS/s, 16320 samples a snapshot / 52 a second over SDIO to the P4, so 0.85 MS/s (D); ceiling about 3.9 MS/s from the 4 ms dead time (D); the C6 does not limit the P4's 5.6 a second (see the P4 row) [Snapshots](../../samples/snapshots.md#triggered-snapshots), [Sample rates per board](../../samples/rates.md#derived-values)

(cmp-acq-trig-esp32-c6-p4)=
**ESP32-C6 behind P4 (WHY2025)**

- Receive: The P4 passes C6 snapshots through at 5.6 a second, limited by the source, so 91 kS/s (D) [Snapshots](../../samples/snapshots.md#triggered-snapshots), [Sample rates per board](../../samples/rates.md#derived-values)

:::
