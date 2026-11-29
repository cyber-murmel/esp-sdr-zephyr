# ESP32-S3 ring

<!-- nav-start -->
Previous: [Gapless receive](rings.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C6 gapless 80 MS/s](rings-c6.md)
<!-- nav-end -->

This page is one of the rings of [Gapless receive](rings.md); the others are [ESP32-C6 gapless 80 MS/s](rings-c6.md), [ESP32-S31 dump-engine ring](rings-s31-dump.md), [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) and [ESP32-S31 diagnostic-bus ring](rings-s31-diag.md).

## Circular capture

- With `DUMP_CTRL` 0x24000 the engine writes a 16384-pair ring repeatedly and exposes its write
  index at 0x60033d60.
- Switching the bank select while it runs splits the stream into gapless units.
- `lib/esp_sdr/src/esp_sdr_ring.c` (from upstream) rotates through banks 0 to 2 and proves
  continuity with sentinel windows.
- The switch must come within 2000 pairs (125 us at 16 MS/s) of its threshold.
- A bank must be filtered before the engine comes round to it again.

## Three banks and the decimating FIR

The dump engine runs in circular mode through three SRAM banks at 16 MS/s, and a two-stage
decimating FIR on the vector unit filters every bank (`esp_sdr_ring_run()`, ported from upstream
esp-sdr). The output rates and item sizes a host gets are in
[osmosdr](../../apps/osmosdr/README.rst).

## Filter budget

At 16 MS/s the ring CPU has 15 cycles per pair (240 MHz). The filter spends them as follows at
decimation 64:

| Step | Cycles per pair |
|---|---|
| Unpack | 3.0 |
| fs/4 mix | 1.6 |
| Stage 1 | 4.5 |
| Stage 2 | 2.6 |
| The app's packing | about 1 |

- The multiply-accumulate chain on the single `accx` accumulator, not the instruction count,
  limits stage 1.
- What osmosdr measured (12.7 to 13.3 cycles) is in [osmosdr](../../apps/osmosdr/README.rst).

## Interrupts inside the ring

- The ring runs on CPU 1 under `arch_irq_lock()`: on SMP, `irq_lock()` takes a global lock and
  would stall the other CPU.
- Nothing may be pinned to that CPU meanwhile, and no flash writes may happen (code from flash
  would stall).
- The vector registers it uses are not part of any thread context.
- The ring masks interrupts on its CPU and opens short windows for the kernel timer and IPIs
  (`irq_window()`).

### The Wi-Fi MAC on line 0

- **Problem.** CPU interrupt line 0 is the Wi-Fi MAC's (`ETS_WMAC_INUM`). It fires for every packet
  the Wi-Fi receiver decodes at the tuned frequency, hundreds of times a second on busy air, and its
  handler is far longer than a window.
- **Symptom.** The ring abandoned units until the run failed. The receive path then lost whole
  frames, in snapshots that came and went with the neighbours' traffic and flipped with unrelated code
  changes.
- **Fix.** `esp_sdr_ring_run()` disables line 0 on its CPU for the run and serves the interrupt
  afterwards.
- **Check.** `ring irq windows` and `lines` in `wpan status` show how many windows ran and which
  lines were pending (0x40 is the tick timer; 0x41 would be the MAC). With the fix, abandoned units
  stay at 0 even with the C6 sending back to back.

### Scheduler IPIs and esp_timer

- Without `CONFIG_IPI_OPTIMIZE`, Zephyr sends the other CPU an IPI for every thread it makes ready,
  even one pinned away from it.
- With the Wi-Fi driver, CPU 1's IPI happened to get line 0 and waited out each run with the MAC.
  Without the driver it got line 1.
- Then wpan's ring opened some 1700 windows a second (its PHY thread sleeps 100 us at a time: worst
  lateness 110 pairs instead of 7, a few lost pairs), Ubertooth's 32 (2026-11-15).
- `lib/esp_sdr/Kconfig` turns the option on for SMP builds with the ring, whose cooperative thread
  then draws none.
- The esp_timer interrupt lands on the CPU that starts the timer. Without the driver the first
  `esp_sdr_init()` did that (Ubertooth's main, on CPU 1: the PHY's PLL tracking opened a window a
  second), so lib/esp_sdr starts it at boot, on CPU 0.

## Decimation by four

The ring also delivers 4 MS/s, with the boxcar-4 setup of `esp_sdr_ring_run()` (`shift_fs4`),
built with `CONFIG_ESP_SDR_RING_BOX4`. It mixes by -4 MHz and sums 4 pairs on the vector unit, a
boxcar whose nulls fall on the bands 4 and 8 MHz off, which would otherwise fold onto the channel.
With the LO 4 MHz below the wanted channel, the channel appears at DC in the stream
([Tuning](../radio/tuning.md)).

### Against every 4th pair

Taking every 4th pair instead is cheaper, but it folds the bands 4 MHz above and below the channel
onto it, with their noise, and puts a signal 4 MHz away on top of the wanted one. The comparison
was made in Ubertooth on 2026-11-12.

| | Every 4th pair | Boxcar of 4 |
|---|---|---|
| CPU 1, cycles a pair (budget 15) | 8.2 | 11.4 to 12.1 |
| Units of 1024 pairs (64 us) | | 90 % abandoned |
| Units of 2048 pairs (128 us) | | about one abandoned a second |
| Units of 3072 pairs (192 us, the default) | | none abandoned in a minute, at 11.7 cycles a pair |

- The boxcar had first been ruled out as too slow.
- Its passband is centered 4 MHz above the LO, so on 2026-11-12 Ubertooth's LO first moved from
  3 MHz above the channel to 5 MHz below it, the channel at +1 MHz; it now sits 4 MHz below, the
  channel at DC (above). Taking every 4th pair, the channel lands at +1 MHz from either side.
- The boxcar gained some 3 dB at the edge of sensitivity. The measurements are in
  [ubertooth internals](../apps/ubertooth-internals.md), the simulation in
  [GFSK and Bluetooth LE](../modem/gfsk.md), the 802.15.4 side in
  [IEEE 802.15.4](../modem/ieee802154.md).
- The -fs/4 rotation and the sums of 4 are one bin of a 4-point DFT
  ([ubertooth internals](../apps/ubertooth-internals.md)).

## Unit size and cost

Measured on 2026-10-12 on the XIAO S3 against the C6, for the 802.15.4 ACK:

- At 1024-pair units the ring keeps up: 8.5 cycles per pair, downsampling sink included (budget 15).
- The worst switch came 60 to 137 pairs late (limit 896); no unit was abandoned over minutes.
- This needed a faster downsampling path. With an empty sink it took 9.3 cycles per pair before
  (every store reloaded the run state, the build does not assume strict aliasing) and 3.05 after.
- Why the 802.15.4 driver keeps to 1024-pair units is in
  [IEEE 802.15.4](../modem/ieee802154.md#sending-acks).

## Switch lateness histogram

`esp_sdr_ring_stats.late_hist` counts every unit switch by how many pairs it came after its
threshold, in power-of-two bins: 0, 1, 2-3, 4-7, ... 1024-2047, 2048 and more (13 bins,
`esp_sdr_ring_late_bin()`). One `nsau` and an increment where `late_max` is updated, with
interrupts masked: a few cycles a unit. A unit later than the limit is counted too, then the run
fails with `ESP_SDR_RING_LATE`.

- wpan: `wpan status` prints `ring switch lateness, pairs:units: ...` (all runs, empty bins left
  out) next to `late max`.
- osmosdr: `sdr status` prints the same line (all runs since boot; not in the USB stats struct,
  so `esdr_usb stats` still shows only `late max`).

`CONFIG_ESP_SDR_RING_LATE_PAIRS` (0 to 2000, default 0) sets the lateness the ring allows.
0 keeps `late = min(2000, sg - 128)`, `sg = min(3072, unit)` and `eg = min(4096, 2 late + 128)`
(896, 1024 and 1920 at 1024-pair units: 2944 sentinel words a unit; 7168 at the default unit).
A value from 64 uses `late = min(value, that)`, `sg = late + 128` and `eg = 2 late + 128`: a
unit starts at most `late` after its earliest start and ends at most `2 late` after its earliest
end, plus 64 pairs of margin each. With 256 that is 384 + 640 words a unit at any unit length.
A switch later than the limit still fails the run with LATE and restarts it, counted. A smaller
`late` also moves the point where the filter stops starting slices (`thr + late / 2`) earlier.
`geom_init()` is in `lib/esp_sdr/src/esp_sdr_ring_geom.h` and unit tested for every unit length
(`tests/unit/ring_geom`).

Measured 2026-11-24: worst switch 439 pairs under osmosdr on the XIAO (rx at 250 kS/s and 1 MS/s,
30 s each; 104 in a second run), 65 to 69 under wpan on the DevKitC (about a million units in 60
s); nearly every unit is at most 7 pairs late. A limit of 768 ran without a LATE error and left
cycles a pair unchanged (osmosdr 14.28 and 13.32, wpan 8.65), so the default stays.

## Raw mode

- `ESP_SDR_RING_DECIM_RAW` (`CONFIG_ESP_SDR_RING_RAW`) gives the sink the unpacked 16 MS/s stream,
  in chunks of up to 512 pairs with 64 pairs of history in front.
- It costs the unpack's 3 cycles per pair on the ring CPU, plus about 1 for the history.
- An image that runs the ring only raw leaves the decimating FIR out (`CONFIG_ESP_SDR_RING_FIR=n`,
  about 1 KiB of IRAM).
- The [Channelizer](../modem/channelizer.md) takes this input.

## Spare bank and snapshot play from a run

With `esp_sdr_ring_cfg::spare_bank` and `esp_sdr_ring_burst_*()` a run can transmit without
stopping for long. The 802.15.4 ACK is the example ([IEEE 802.15.4](../modem/ieee802154.md)):

- The ring runs units of 1024 pairs and rotates through banks 0 and 1 only, so bank 2 is the CPUs'
  for the ACK waveform for the whole run.
- Armed with the frame's end pair, the run builds the rest of the waveform between its polls and
  stops at the first unit boundary at or after the end.
- It hands the last unit to the PHY and switches the front end to TX without the settle wait.
- It plays bank 2 once when CPU 0 fires (or drops it on a cancel or at the limit), switches back to
  RX and restarts the capture.
- The pair index keeps counting real time over the gap, so the PHY resets there as at any gap.

`spare_bank_app` is the same split for an app: the ring rotates through banks 0 and 1 and leaves
bank 2 (64 KiB of internal RAM) to the app. [Transmit](transmit.md#turnaround) links here.

## Ring stage

- `esp_sdr_ring_stage.h`: the ring's sink writes SRAM bank 2 from IRAM, with `spare_bank_app` and
  units of 2048 pairs; 16240 samples, 8 ms at 2 MS/s.
- The reader of the stage places itself from its own position after a lap. A place found against
  the written count alone lost the index once the newest hole was 2^31 samples old, 18 minutes at
  2 MS/s.
- MicroPython's Pcap engine uses it ([pcap internals](../apps/pcap-internals.md)).

<!-- nav-start -->
Previous: [Gapless receive](rings.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C6 gapless 80 MS/s](rings-c6.md)
<!-- nav-end -->
