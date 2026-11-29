# ESP32-S31 dump-engine ring

<!-- nav-start -->
Previous: [ESP32-C6 gapless 80 MS/s](rings-c6.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md)
<!-- nav-end -->

This page is one of the rings of [Gapless receive](rings.md); the others are [ESP32-S3 ring](rings-s3.md), [ESP32-C6 gapless 80 MS/s](rings-c6.md), [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) and [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md).

`esp_sdr_dumpring_*()` (`include/esp_sdr/esp_sdr_dumpring.h`, `CONFIG_ESP_SDR_DUMPRING`) is a ring
without the diagnostic bus. The VIEWE board's panel uses 4 of the bus ring's signals
(`LCD_DATA_OUT_PAD_OUT0..3` carry Q[9:6]), so there this is the only gapless receive.

## Turning TCM groups

- The dump engine's writer runs without a stop in its circular mode. It writes whichever TCM group
  the ownership register gives it, from the same index on; upstream's continuous spectra turn it
  the same way.
- The run gives the writer group 2 for units of 1536 words, and the capture bank's group 3 only
  while it copies a unit out of group 2 ([SRAM bank ownership](index.md#sram-bank-ownership)).
- Sentinel words in group 2 find each unit's ends. Group 3 needs none: its words of a turn run
  from where one unit ended to where the next one starts.
- A first version marked and checked group 3 as well, and every end matched over 10000 turns. The
  marks and scans cost the CPU near 4 cycles of the 16 a word it has at 20 MS/s.
- 1 s at 20 MS/s: 19999813 of the 20000754 words its time allows (the rest the unread last unit and
  the settling start), 10800 turns.
- A turn takes up to 21 us, a fifth of the time. The other core waits in its stall interrupt
  meanwhile (the ROM's data is in group 3): a busy thread there keeps 74 % of its speed.

## TCM load costs

A load from TCM stalls its use some 5 cycles at 320 MHz.

| Copying 2048 words | Cycles a word |
|---|---|
| Unrolled, the loads first | 2.4 |
| `memcpy` | 2.7 |
| Through a volatile pointer with a masked index | 7 |
| Storing alone | 3 |
| A loop that uses each word as it loads it | near 10 |

## Low rates

On the VIEWE board, MicroPython streams into a buffer through this ring
([micropython](../../apps/micropython/README.rst)).

### Up to 312.5 kS/s

- The dump ring runs on CPU 1, the image built for both cores with only the radio worker there.
- Its decimator in `cmod/esdr_local.c` carries its state from one call to the next.
- It captures at 20 MS/s as the bursts do, with PIE copies in the ring's turns. The decimator takes
  12 of the 14.6 CPU cycles a word it has at 250 kS/s.
- 250 kS/s and below ran 30 to 60 s without a gap. 312.5 kS/s restarts some 1.3 times a second,
  a gap each.
- Meanwhile CPU 0 waits about a tenth of the time (the ring's turns), and the panel keeps 59
  frames a second without an underrun.

### 2 MS/s

- At 2 MS/s the ring captures at 10 MS/s. The decimator takes every word into a third-order CIC of
  ratio 5, straight to the rate, with no half-band.
- The CIC is 2.6 dB down at 500 kHz; what lies 1.5 MHz off folds in 30 dB down.
- The analog filter alone keeps out what lies 10 MHz from the centre: some 12 dB on the LO's side
  (its narrowest setting), 28 dB on the other.
- So the LO goes to the side of the band's nearer edge: above the centre from 2441.75 MHz on, where
  Bluetooth LE's channel 39 and 802.15.4's 25 and 26 then face out of the band.
- The exception is a crystal harmonic (every 40 MHz) that would fold in on that side. The
  decimator takes the mirrored band with I and Q swapped, at no cost.
- On the VIEWE board, Bluetooth LE 39 then saw 107 wideband bursts in 15 s against 2629 on 37.

### PSRAM stalls

- Into a buffer the 2 MS/s stream ran 10 s without a gap while CPU 0 idled.
- CPU 0's PSRAM traffic stalls the decimator's stores into a PSRAM buffer: the run restarted 65
  times in 5 s with the Pcap detector reading it, and collapsed under PSRAM copies on CPU 0.
- So the Pcap engine has the decimator write the ring stage from IRAM, in the capture bank (TCM
  group 3) past the dump ring's words.
- Group 2 cannot hold it: during a run it is the engine's but for the turns (CPU reads give the
  engine's words, CPU writes are lost). Group 3 is the CPUs' but for the turns, which park the
  other core.

<!-- nav-start -->
Previous: [ESP32-C6 gapless 80 MS/s](rings-c6.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md)
<!-- nav-end -->
