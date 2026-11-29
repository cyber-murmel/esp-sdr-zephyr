## Sizing and timing

The timing values come from the protocol specs. The buffer sizes are arithmetic at 16-bit I/Q
(4 bytes per complex sample) and become final once the detector window and filter are chosen.

| Item | Value | Basis |
|---|---|---|
| BLE 1M preamble + access address | 40 µs | BLE spec |
| 802.15.4 sync header (preamble + SFD) | 160 µs | 802.15.4 O-QPSK PHY |
| BLE inter-frame space | 150 µs | BLE spec |
| 802.15.4 ACK turnaround | 192 µs | 802.15.4 spec; see [The deadline](../ieee802154.md#the-deadline) |
| Lookback (delay line) | 64 µs + filter length | detector delay estimate + margin |
| Hang time | 250 µs | covers a reply after the gap |
| Raw delay line at 40 MS/s | 2560 samples, about 10 KB | 64 µs × 40 MS/s |
| Per-channel rate, BLE grid | 4 MS/s | 2 MHz spacing × oversample 2 |
| Channels in 40 MHz | about 20 BLE, 8 of 16 802.15.4 | 2 MHz and 5 MHz spacing |
| One BLE capture, longest 1M packet (about 2.1 ms) + hang | about 9400 samples, about 37 KB | 2.37 ms × 4 MS/s |

### Slab and delay line

The last row sizes the capture slab: a few dozen BLE captures in flight need about 1 MB, which
points at PSRAM for the slab.

As of the design note (2026-10-15), no chip has a gapless 16-bit 40 MS/s input. The delay line on
the inputs that exist:

- the ESP32-C5's 40 MS/s diagnostic-bus stream carries one byte per sample (4-bit I and Q), so
  2560 bytes;
- the ESP32-S3 ring runs at 16 MS/s, so 1024 pairs.

