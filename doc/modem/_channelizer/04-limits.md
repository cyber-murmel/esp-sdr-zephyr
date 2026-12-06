## Limits

- **Peak load.** Gating lowers the average load, not the peak: while the gate is open, the channelizer must keep up with the full input rate. At 2.4 GHz, Wi-Fi will hold the gate open much of the time.
- **Grids.** One instance serves one uniform grid. BLE and 802.15.4 together need two instances or a finer common grid (1 MHz). On the ESP32-S3 the grid must fit the ring's 16 MHz.
- **Gapless mode.** With both gates off, all eight channels need more cycles than the ESP32-S3 has to spare, so it is a debugging mode ([Results](#results)).
- **Overruns.** On the air with the gates on, a few percent of the BLE captures end in an overrun ([Results](#results)).
- **Decimator bank.** Three 802.15.4 channels at 4 MS/s cost 3.8 times their budget (M, [Results](#results)).
- **ESP32-C5.** Its diagnostic-bus ring runs at 40 MS/s and 4 bits. A bank would need a decimating stage in front of it.
- **Host side.** USB rules out a host-side channelizer. Raw 40 MS/s at 8 bit is 80 MB/s, 80 to 160 times the rates of the [host transports](../../samples/transports.md) (D). Gated raw bursts to the host work only below about 1 % duty cycle: occasional snapshots, not gapless sniffing.
- **Compute.** The design expected that no chip could run a polyphase channelizer at 40 MS/s (D). The ESP32-S3 runs 8 channels at 16 MS/s instead. A gapless multi-channel capture needs the channelizer on the chip, at a rate and channel count the chip can carry.

Open points: capture rates on the air, the remaining overrun source, the decimator bank's budget, mixed grids, the C5, and the PHY's own energy detection as a cheaper wideband gate. The design history behind these limits is in the [design note log](../../dev/channelizer-measurements.md#design-note-2026-10-15).

:::{dropdown} Sizes at design time
These values are arithmetic from the design note, at 16-bit I/Q (4 bytes per complex sample). They become final once the detector window and filter are chosen. The full table is in the [log](../../dev/channelizer-measurements.md#sizing-and-timing).

- The lookback is 64 us plus the filter length, and the hang time is 250 us, which covers a reply after the gap.
- The per-channel rate of the BLE grid is 4 MS/s (2 MHz spacing, oversample 2).
- One BLE capture of the longest 1M packet plus hang is about 9400 samples, about 37 KB. A few dozen in flight need about 1 MB, which points at PSRAM for the slab.
:::
