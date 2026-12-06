## What replaces the Ubertooth One

| Ubertooth One | Here |
| --- | --- |
| LPC1758 image, USB bulk IN 0x82 with 64 byte packets, vendor requests on EP0 | `src/ubt_usb.c`, `src/ubt_ctrl.c`, `src/ubt_queue.c` |
| CC2400 radio: GFSK demodulator with bit clock, carrier sense, RSSI, sync word detector | software on the 4 MS/s ring stream: `gfsk_demod`, `ubt_rssi`, `ubt_le` |
| CC2400 transmit (GFSK modulator, packet engine) | `gfsk_mod`, `ubt_tx` on the DAC |
| Spectrum analyzer: retune per MHz, read RSSI | wideband snapshots and an FFT: `ubt_specan` |
| Timer0: CLKN 3.2 kHz, CLK100NS | one timeline from the CPU cycle counter: `ubt_clock` |
| LPC IAP serial number, part number | the chip's MAC in the serial, a fixed part id |

- The USB protocol is `src/upstream/ubertooth_interface.h` (unchanged, GPL-2.0-or-later).
- The host tools check `bcdDevice`, open interface 0 and use bulk IN 0x82. The API version and the
  USB IDs they accept are in [ubertooth](../../../apps/ubertooth/README.rst).

## Signal path

- The app takes the ring's 16 MS/s as 4 MS/s through the boxcar-4 setup of `esp_sdr_ring_run()`
  (`shift_fs4`), which [Gapless receive](../../samples/rings.md) describes.
- The LO sits 4 MHz below the wanted channel ([Tuning](../../radio/tuning.md)). So the channel appears
  at DC in the stream, and the LO leakage, mixed to -4 MHz, on one of the boxcar's nulls.
- How the demodulator reads the 8-bit samples, and where its own sums put their nulls, is in
  [GFSK and Bluetooth LE](../../modem/gfsk.md).

### History: earlier placements

- Until 2026-11-12 the channel sat at +1 MHz: the LO 5 MHz below, the demodulator's sum after a
  derotation by 1 MHz. There the bands 3 and 5 MHz off folded in past the nulls.
- Before the sums, the ring took every 4th pair, with the LO 3 MHz above.

## The sample ring

- The ring's sink (CPU 1) keeps the stream in a ring of 8192 samples (2 ms) in internal RAM, 8 bits
  each.
- A sample is the int16 stream >> 6: the ADC's 10 bits without the lowest two, far below the noise
  at gain 60.
- The mode thread (CPU 0) reads it in chunks of 256 through `src/ubt_rx_sess.c`, the session the
  demodulating modes share: tune, demodulate, gaps and ring restarts.
- The session keeps one 64 bit timeline of the samples (`ubt_clock`) for le_conn, the promiscuous
  mode and the packets' time stamps.
- A ring in PSRAM was tried. Its stores cost the masked ring CPU some 13 cycles a pair (the ring
  went from 5 to 18.6 cycles a pair, over its 15), and it abandoned most units.

### Holes and laps

Measured 2026-11-12, afternoon.

#### A queue of holes

- The ring's sink records each hole in the stream (the start of a run, an abandoned unit) before it
  publishes the samples after it. The reader delivers what precedes a hole, then skips it.
- There was one record. A second hole before the reader reached the first replaced it, and the
  first hole's slots went out as samples: the stream of one lap before, at the start of a run the
  previous channel's.
- The records are a queue of 8 now (`src/ubt_sring.h`, a header so that the hot reader inlines its
  common path). A reader more holes behind than that drops the stream up to the writer.
- `ubt rx stats` counts since boot the holes skipped with a later one recorded already (where the
  single record failed) and the times records were lost. In the runs below both stayed at 0.

#### The model test

- A unit test (`tests/unit/ubertooth_core/src/sring.c`) runs the bookkeeping against a model ring
  whose slots remember the index written to them, the sink and the reader interleaved at random
  over 400000 steps.
- It found an older flaw. The sink writes a call's samples (up to 80) before it publishes them;
  after a hole far beyond the published position, a copy of the oldest slots taken meanwhile passed
  the check against that position.
- The sink now publishes first how far it is about to write (`wmax`), and the reader checks against
  that.
- Each fix has a test that fails without it: with the single record a sample of the lap before is
  taken; checked against the published position, sample 36 holds 100.

#### Publishing without atomics

- The sink publishes with plain stores and the barriers they need. `atomic_set()` is a compare and
  swap loop through `xtensa_cas()`, the PSRAM atomics emulation, some 30 cycles a call.
- The ring costs 11.82 cycles a pair against 11.85 before (12.05 with a second `atomic_set()` for
  `wmax`).
- Both images abandoned 119 units in each 2 minute run, one a second, where the night before showed
  none in a minute: not this change, and not explained yet.
- They were gone with [the sink's 8-bit pack](#the-sinks-8-bit-pack) that evening.
  [Long runs](#long-runs) (night) gives units of 3072 as what ended the abandoned units.

#### The lap check

- The copy of `ubt_radio_rx_read8()` reaches 80 to 95 samples of history back from the read
  position, and the old lap check left that out.
- A reader that crept into the last 95 samples before a lap had its copy dropped and skipped to the
  writer, some 8100 samples. A lap that keeps three quarters of the ring loses some 2000 instead.
- By its samples a lap, about a quarter of the committed image's laps were such drops. The check
  now leaves room for the history.

#### Layout sensitivity

Sniffing channel 37 for 2 minutes at a time, alternating with the committed image (A):

- The new reader first lost six to seven times as much of the stream, with three to ten times the
  laps, whichever way a lap went (B, C).
- The cause was the hole handling out of line in flash: 200 B that moved the flash code after it,
  the USB stack among it, and with it what CPU 0's 16 KB instruction cache holds.
- Inline in the reader's IRAM, with the flash code where the committed image has it, the laps were
  A's again (D).

#### Laps by image

Laps here are the gaps less the ring's 119 abandoned units:

| Image | Runs | Stream lost | Laps a run | Samples a lap |
| --- | --- | --- | --- | --- |
| A, committed | 12 | 0.000 to 0.069 %, mean 0.024 | 1 to 83, mean 30 | 3900 |
| B, hole handling in flash, a lap keeps 3/4 of the ring | 4 | 0.13 to 0.36 %, mean 0.22 | 242 to 650, mean 408 | 2600 |
| C, in flash, a lap skips to the writer | 3 | 0.13 to 0.27 %, mean 0.20 | 74 to 156, mean 112 | 8400 |
| D, inline, skips to the writer | 3 | 0.002 to 0.093 %, mean 0.032 | 2 to 55, mean 20 | 8100 |
| E, inline, a lap keeps 3/4 (a quiet hour: 16 to 18 % open) | 3 | 0.000 to 0.002 %, mean 0.001 | 2 to 7, mean 5 | |

- With the layout as before, a lap ends a short stretch of load. In the one pair with laps (D 55,
  A 56) skipping to the writer lost 8100 samples a lap against A's 3200, so a lap keeps three
  quarters of the ring again (E).
- E's runs fell into a quiet hour and lost as little as A's between them.
- The queue and the hole handling take 264 B below the banks (1224 B free).
- The instruction cache is a lever of its own: 200 B of flash code moved made CPU 0 lap several
  times as often ([CPU 0 and the instruction cache](#cpu-0-and-the-instruction-cache)).

### The sink's 8-bit pack

Measured 2026-11-12, evening.

- The sink converted the ring's int16 output to the sample ring's 8 bits in a scalar loop.
- That took 15 instructions a sample. With 4 pairs a sample it was some 3.75 of CPU 1's 11.8 cycles
  a pair.
- The vector version is `src/ubt_pack8.S`. It does unaligned loads of the source, >> 6 as a multiply
  by 1 with SAR 6, the clamp at 127, and the low bytes by `ee.vunzip.8`.
- The head up to the ring slot's 16 byte boundary and the tail are scalar.
- The ring then costs 8.7 to 8.8 cycles a pair.
- The units the ring abandoned once a second (119 in each 2 minute sniff, the committed image too)
  are gone: 0, 0 and 1 in three sniffs alternating with the committed image, which abandoned 119 in
  each.
- A check at boot (`src/ubt_pack.c`) runs the kernel against C over 1600 cases: every alignment of
  the ring slot and of the source, lengths 0 to 99, the int16 range and the stream's.
- The sink falls back to C if one differs.

#### The flash layout kept

- None of it is flash code: the check runs from IRAM, and `ubt_radio.c`'s `pack()` keeps its C
  loop, starting where the vector unit stopped.
- The image's flash code is the committed one's byte for byte (every flash function's address and
  size), since code added in flash moved the flash code after it
  ([Holes and laps](#holes-and-laps)).
- Even with the instructions unchanged it moved 4 bytes: without `pack()`'s loop, GCC's debug
  scopes of the code inlined into `ring_thread_fn()` came out otherwise, and the assembler aligned a
  branch target in it differently.
- The price is IRAM: 504 B are free below the banks.

#### CPU 1's remaining budget

- The -fs/4 rotation and the sums of 4 are one bin of a 4 point DFT
  (I = (i0 - i2) + (q1 - q3), Q = (q0 - q2) - (i1 - i3)).
- They are done in two passes of the ring library (`rot_fs4`, then `sum4`), whose fusion would save
  some 1.5 cycles a pair more.
- The headroom could take a longer decimation filter, for part of the front end's 1 dB
  ([GFSK and Bluetooth LE](../../modem/gfsk.md)).

## CPU 0 and the instruction cache

CPU 0 runs the mode thread, the demodulator and USB. How much of the stream it loses depends on
USB's share of it and on what its 16 KB instruction cache holds.

### USB polls

Measured 2026-11-11, evening.

- The bigger cost was outside the demodulator. On the air each of its parts took about 1.5 times its
  bench time, as the cycle counts include whatever preempts the mode thread.
- Thread run times (`CONFIG_THREAD_RUNTIME_STATS`) over a 20 s sniff: the mode thread 12.6 s,
  `usbd` 3.7 s, `usb_otg` 2.2 s, about 30 % of CPU 0 in USB.
- The host polls with `UBERTOOTH_POLL`, a control transfer, about 975 times a second (19510 polls,
  1606 of them with a packet).
- That is some 270 us of CPU 0 a poll, against 45 us with CPU 0 otherwise idle.

#### Cache eviction

- A profiler showed why. It was then the app's `ubt prof`: the ring sink on CPU 1 recorded CPU 0's
  program counter and thread once a sink call.
- The library's `CONFIG_ESP_SDR_CPU_PROF` and `prof` replace it ([Profiles of CPU 0](#profiles-of-cpu-0)).
- The instruction cache is 16 KB. A poll runs some 15 KB of the USB stack from flash.
- That is 79 functions: the DWC2 driver's interrupt handler and thread, usbd's control transfers
  and the buffer pool's heap.
- The mode loop ran another 7 KB of flash code per chunk, so each evicted the other.

#### Two changes

| Change | USB threads, share of CPU 0 |
| --- | --- |
| Before | 26 % |
| The mode loop's per chunk code in IRAM (the reader, the session's poll, the demodulator's entry, the finder's feed and gap search: 4.3 KB) | 18 % |
| An empty POLL in the BLE modes waits up to 4 ms for a packet (`ubt pollhold`), so the polls come at the pace of the packets | 5 % |
| ... up to 16 ms (2026-11-12; the same packets in interleaved runs, none dropped) | 4 % (7 against 4 % in a profile of its own) |

#### The poll hold

- The wait relies on the host controller retrying the NAKed data stage by itself, without an
  interrupt on the device (the DWC2 driver does not enable the IN token interrupts).
- It changes nothing the tools see: a packet goes out as soon as it is queued, a burst of them back
  to back.

On the air (one image, the wait off and on alternating, three rounds of 20 s on channels 37 and
38):

| Wait | Samples lost | Packets with a good CRC (mean of 6) | Demodulator, open / closed |
| --- | --- | --- | --- |
| off | 19 to 25 %, mean 22 | 1525 | 90 to 92 / 15 cycles a sample |
| 4 ms | 14 to 17 %, mean 16 | 1638 | 75 / 12 to 13 |

#### The kernel's atomics

- What is left of the USB cost is mostly the kernel's: every atomic operation is a call
  (`xtensa_cas`, out of line since atomics in PSRAM are emulated), some 4 % of CPU 0.
- Inlining its fast path would take several KB of IRAM.

#### Long runs

Measured 2026-11-12, night.

- Over 5 minutes of sniffing on channel 37 (some 20 % of the samples open) 0.23 % of the stream was
  lost in 953 gaps, two thirds of them found with the squelch open.
- In long stretches of open squelch (Wi-Fi keeps it open too) the full path, the finder and USB
  together come to a little over the 60 cycles, and the 2 ms ring laps.
- Two changes halved it (0.10 %, 599 gaps).
- First change: the slicer's assembly now also runs before a burst is acquired, up to where the C
  acquires it. The C slicer had cost some 2.6 cycles a sample of the open time, as Wi-Fi and noise
  moved the burst edge again and again.
- Second change: an empty POLL waits up to 16 ms instead of 4 (USB from 7 to 4 % of CPU 0).
- The rest of the gaps (about one a second) were the ring's abandoned units of 2048 pairs, gone in
  units of 3072.
