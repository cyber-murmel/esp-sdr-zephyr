# ESP32-S31 dump-engine ring

<!-- nav-start -->
Previous: [ESP32-C6 gapless 80 MS/s](rings-c6.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md)
<!-- nav-end -->

The S31 dump ring receives gapless at 20 MS/s or lower without the diagnostic bus. This page shows how it turns the memory groups and what limits the rate. It is one ring of [Gapless receive](rings.md).

## Status

| Property | Value |
|---|---|
| Library call | `esp_sdr_dumpring_*()` (`CONFIG_ESP_SDR_DUMPRING`) |
| Header | `include/esp_sdr/esp_sdr_dumpring.h` |
| Rate | 20 MS/s or lower |
| Memory | TCM groups 2 and 3, units of 1536 words |
| Panel on VIEWE | uses 4 of the bus ring's signals, so this is the only gapless receive there |

On the VIEWE board, MicroPython streams into a buffer through this ring ([micropython](../../apps/micropython/README.rst)). The panel uses `LCD_DATA_OUT_PAD_OUT0..3`, which carry Q's top four bits.

## How it works

### Turning TCM groups

The dump engine's writer runs without a stop in its circular mode. It writes whichever TCM group the ownership register gives it, from the same index on. Upstream's gapless spectra turn it the same way.

- The run gives the writer group 2 for units of 1536 words.
- The bank's group 3 goes to the writer only while the CPU copies a unit out of group 2 ([SRAM bank ownership](chain.md#sram-bank-ownership)).
- Sentinel words in group 2 find each unit's ends.
- Group 3 needs none: its words of a turn run from where one unit ended to where the next one starts.

A first version marked and checked group 3 as well, and every end matched over 10000 turns. The marks and scans cost the CPU near 4 cycles of the 16 a word it has at 20 MS/s.

A turn takes up to 21 us, a fifth of the time. The other core waits in its stall interrupt meanwhile, because the ROM's data is in group 3. A busy thread there keeps 74 % of its speed (M, [log](../dev/ring-measurements.md#s31-dump-ring-turns)).

:::{dropdown} TCM load costs
A load from TCM stalls its use some 5 cycles at 320 MHz. Copying 2048 words costs these cycles a word (M, [log](../dev/ring-measurements.md#s31-dump-ring-turns)):

| Copy | Cycles a word |
|---|---|
| Unrolled, the loads first | 2.4 |
| `memcpy` | 2.7 |
| Through a volatile pointer with a masked index | 7 |
| Storing alone | 3 |
| A loop that uses each word as it loads it | near 10 |
:::

### Up to 312.5 kS/s

- The dump ring runs on CPU 1, the image built for both cores with only the radio worker there.
- Its decimator in `cmod/esdr_local.c` carries its state from one call to the next.
- It captures at 20 MS/s as the snapshots do, with PIE copies in the ring's turns.
- The decimator takes 12 of the 14.6 CPU cycles a word it has at 250 kS/s (M, [log](../dev/ring-measurements.md#s31-dump-ring-turns)).

CPU 0 waits about a tenth of the time in the ring's turns. The panel keeps 59 frames a second without an underrun (M, same log).

### 2 MS/s

At 2 MS/s the ring captures at 10 MS/s. The decimator takes every word into a third-order CIC of ratio 5, straight to the rate, with no half-band.

- The CIC is 2.6 dB down at 500 kHz; what lies 1.5 MHz off folds in 30 dB down.
- The analog filter alone keeps out what lies 10 MHz from the center: some 12 dB on the LO's side (its narrowest setting), 28 dB on the other.
- So the LO goes to the side of the band's nearer edge.
- From 2441.75 MHz on that is above the center, and Bluetooth LE's channel 39 and 802.15.4's 25 and 26 then face out of the band.
- The exception is a crystal harmonic (every 40 MHz) that would fold in on that side. The decimator takes the mirrored band with I/Q swapped, at no cost.

## Pitfalls

### PSRAM stalls

- **Problem.** CPU 0's PSRAM traffic stalls the decimator's stores into a PSRAM buffer.
- **Symptom.** The 2 MS/s run restarted 65 times in 5 s with the Pcap detector reading the buffer. It collapsed under PSRAM copies on CPU 0 (M, [log](../dev/ring-measurements.md#s31-dump-ring-turns)).
- **Fix.** The Pcap engine has the decimator write the ring stage from IRAM, in the bank (TCM group 3) past the dump ring's words.
- **Check.** No run of this fix is recorded. The baseline is the 2 MS/s stream into a PSRAM buffer, gapless for 10 s while CPU 0 idled (M, same log).

Group 2 cannot hold the stage: during a run it is the engine's but for the turns (CPU reads give the engine's words, CPU writes are lost). Group 3 is the CPUs' but for the turns, which park the other core.

## Results

- 1 s at 20 MS/s delivered 19999813 of the 20000754 words its time allows over 10800 turns (M, [log](../dev/ring-measurements.md#s31-dump-ring-turns)). The rest is the unread last unit and the settling start.
- 250 kS/s and below ran 30 to 60 s gapless (M, same log).
- 312.5 kS/s restarts some 1.3 times a second, a gap each (M, same log).
- On the VIEWE board, Bluetooth LE channel 39 saw 107 wideband bursts in 15 s against 2629 on channel 37 (M, same log).

## Further reading

- **Go deeper:** [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md): the ring that needs the bus.
- **Evidence:** [Ring measurements](../dev/ring-measurements.md): the runs behind these values.
- **Look up:** [micropython](../../apps/micropython/README.rst): the app that streams through this ring.

<!-- nav-start -->
Previous: [ESP32-C6 gapless 80 MS/s](rings-c6.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md)
<!-- nav-end -->
