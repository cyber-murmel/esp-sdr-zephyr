# ESP32-S3 ring

<!-- nav-start -->
Previous: [Gapless receive](rings.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C6 gapless 80 MS/s](rings-c6.md)
<!-- nav-end -->

The S3 receives gapless at 16 MS/s: the dump engine writes three SRAM banks in a circle while CPU 1 filters each bank. This page shows how the ring works, what to configure and which pitfalls to avoid. It is one ring of [Gapless receive](rings.md).

## Status

| Property | Value |
|---|---|
| Source | the dump engine, circular over three SRAM banks |
| Rate into the ring | 16 MS/s |
| Filter | two-stage decimating FIR on the vector unit |
| CPU budget | 15 cycles per pair on CPU 1 (240 MHz) |
| Library call | `esp_sdr_ring_run()` |

## How it works

### Circular capture

The engine writes a 16384-pair ring over and over and exposes its write index. Switching the bank select while it runs splits the stream into gapless units. `lib/esp_sdr/src/esp_sdr_ring.c` (from upstream) rotates through banks 0 to 2 and proves continuity with sentinel windows.

Two timing rules hold the ring together:

- The switch must come within 2000 pairs (125 us at 16 MS/s) of its threshold.
- A bank must be filtered before the engine comes round to it again.

The two-stage decimating FIR filters every bank (ported from upstream esp-sdr). The output rates and item sizes a host gets are in [osmosdr](../../apps/osmosdr/README.rst).

:::{dropdown} Filter budget per pair
At 16 MS/s the ring CPU has 15 cycles per pair. At decimation 64 the filter spends them as below. The figures carry no grade here.

| Step | Cycles per pair |
|---|---|
| Unpack | 3.0 |
| fs/4 mix | 1.6 |
| Stage 1 | 4.5 |
| Stage 2 | 2.6 |
| The app's packing | about 1 |

The multiply-accumulate chain on the single `accx` accumulator, not the instruction count, limits stage 1. What osmosdr measured (12.7 to 13.3 cycles) is in [osmosdr](../../apps/osmosdr/README.rst).
:::

### Interrupts inside the ring

The ring runs on CPU 1 under `arch_irq_lock()`. On SMP, `irq_lock()` takes a global lock and would stall the other CPU. The ring masks interrupts on its CPU and opens short windows for the kernel timer and IPIs (`irq_window()`).

- Nothing may be pinned to that CPU meanwhile.
- No flash writes may happen, because code from flash would stall.
- The vector registers it uses are not part of any thread context.

## Configure

| Option | Effect |
|---|---|
| `CONFIG_ESP_SDR_RING_BOX4` | delivers 4 MS/s with a boxcar of 4 |
| `CONFIG_ESP_SDR_RING_RAW` | gives the sink the unpacked 16 MS/s stream |
| `CONFIG_ESP_SDR_RING_FIR=n` | leaves out the decimating FIR (raw-only images) |
| `CONFIG_ESP_SDR_RING_LATE_PAIRS` | sets the lateness the ring allows (0 to 2000, default 0) |

### Decimation by four

The boxcar-4 setup mixes by -4 MHz and sums 4 pairs on the vector unit. Its nulls fall on the bands 4 and 8 MHz off, which would otherwise fold onto the channel. With the LO 4 MHz below the wanted channel, the channel appears at DC in the stream ([Tuning](../radio/tuning.md)).

Taking every 4th pair is cheaper. It folds the bands 4 MHz above and below the channel onto it, with their noise, and puts a signal 4 MHz away on top of the wanted one. The boxcar gained some 3 dB at the edge of sensitivity (M, [log](../dev/ring-measurements.md#s3-boxcar-against-every-4th-pair-2026-11-12)).

| Unit size | Pairs | Boxcar of 4 |
|---|---|---|
| Short | 1024 | 90 % of units abandoned (M) |
| Medium | 2048 | about one unit abandoned a second (M) |
| Default | 3072 | none abandoned in a minute (M) |

The table shows the abandoned units per unit size in Ubertooth ([log](../dev/ring-measurements.md#s3-boxcar-against-every-4th-pair-2026-11-12)). The boxcar costs 11.4 to 12.1 cycles per pair against 8.2 for every 4th pair (M, same log).

The measurements are in [ubertooth internals](../apps/ubertooth-internals.md). The simulation is in [GFSK and Bluetooth LE](../modem/gfsk.md) and the 802.15.4 side in [IEEE 802.15.4](../modem/ieee802154.md). The -fs/4 rotation and the sums of 4 are one bin of a 4-point DFT, as [ubertooth internals](../apps/ubertooth-internals.md) shows.

### Switch lateness

`esp_sdr_ring_stats.late_hist` counts every unit switch by how many pairs it came after its threshold. The bins are powers of two, from 0 up to 2048 and more (13 bins). Updating costs a few cycles a unit, with interrupts masked ([details](../dev/ring-measurements.md#s3-lateness-histogram-and-capture-addresses)).

- A unit later than the limit is counted too, then the run fails with `ESP_SDR_RING_LATE`.
- wpan: `wpan status` prints the histogram next to `late max`.
- osmosdr: `sdr status` prints the same line for all runs since boot.

The worst switch was 439 pairs under osmosdr and 65 to 69 under wpan (M, [log](../dev/ring-measurements.md#s3-switch-lateness-2026-11-24)). Nearly every unit is at most 7 pairs late (M, same log). A limit of 768 left the cycles per pair unchanged, so the default stays.

:::{dropdown} Lateness limit and sentinel geometry
With `CONFIG_ESP_SDR_RING_LATE_PAIRS` at 0 the ring keeps `late = min(2000, sg - 128)`, `sg = min(3072, unit)` and `eg = min(4096, 2 late + 128)`. At 1024-pair units that is 896, 1024 and 1920: 2944 sentinel words a unit; at the default unit 7168.

A value from 64 uses `late = min(value, that)`, `sg = late + 128` and `eg = 2 late + 128`. A unit starts at most `late` after its earliest start and ends at most `2 late` after its earliest end, plus 64 pairs of margin each. With 256 that is 384 + 640 words a unit at any unit length.

A switch later than the limit still fails the run with LATE and restarts it, counted. A smaller `late` also moves the point where the filter stops starting slices (`thr + late / 2`) earlier. `geom_init()` is in `lib/esp_sdr/src/esp_sdr_ring_geom.h` and unit tested for every unit length (`tests/unit/ring_geom`).
:::

### Raw mode

`ESP_SDR_RING_DECIM_RAW` gives the sink the unpacked 16 MS/s stream, in chunks of up to 512 pairs with 64 pairs of history in front.

- It costs the unpack's 3 cycles per pair on the ring CPU, plus about 1 for the history.
- An image that runs the ring only raw saves about 1 KiB of IRAM with the FIR left out.
- The [Channelizer](../modem/channelizer.md) takes this input.

### Spare bank and snapshot play from a run

With `esp_sdr_ring_cfg::spare_bank` and `esp_sdr_ring_burst_*()` a run can transmit without stopping for long. The 802.15.4 ACK is the example ([IEEE 802.15.4](../modem/ieee802154.md)).

- The ring runs units of 1024 pairs and rotates through banks 0 and 1 only, so bank 2 is the CPUs' for the ACK waveform.
- Armed with the frame's end pair, the run builds the rest of the waveform between its polls. It stops at the first unit boundary at or after the end.
- It hands the last unit to the PHY and switches the front end to TX without the settle wait.
- It plays bank 2 once when CPU 0 fires (or drops it on a cancel or at the limit), switches back to RX and restarts the capture.
- The pair index keeps counting real time over the gap, so the PHY resets there as at any gap.

`spare_bank_app` is the same split for an app: the ring leaves bank 2 (64 KiB of internal RAM) to the app. [Transmit](transmit.md#turnaround) links here. At 1024-pair units the ring keeps up at 8.5 cycles per pair, sink included (M, [log](../dev/ring-measurements.md#s3-unit-size-and-cost-2026-10-12)).

### Ring stage

`esp_sdr_ring_stage.h` is a sink that writes SRAM bank 2 from IRAM, with `spare_bank_app` and units of 2048 pairs. It holds 16240 samples, 8 ms at 2 MS/s. MicroPython's Pcap engine uses it ([pcap internals](../apps/pcap-internals.md)).

The reader places itself from its own position after a lap. A place found against the written count alone lost the index once the newest hole was 2^31 samples old, 18 minutes at 2 MS/s.

## Pitfalls

### The Wi-Fi MAC on line 0

- **Problem.** CPU interrupt line 0 is the Wi-Fi MAC's. It fires for every packet the receiver decodes at the tuned frequency, hundreds of times a second on busy air, and its handler is far longer than a window.
- **Symptom.** The ring abandoned units until the run failed. The receive path then lost whole frames, in snapshots that came and went with the neighbours' traffic and flipped with unrelated code changes.
- **Fix.** `esp_sdr_ring_run()` disables line 0 on its CPU for the run and serves the interrupt afterwards.
- **Check.** `ring irq windows` and `lines` in `wpan status` show how many windows ran and which lines were pending. With the fix, abandoned units stay at 0 even with the C6 sending back to back.

### Scheduler IPIs

- **Problem.** Without `CONFIG_IPI_OPTIMIZE`, Zephyr sends the other CPU an IPI for every thread it makes ready, even one pinned away from it. With the Wi-Fi driver, CPU 1's IPI happened to get line 0 and waited out each run with the MAC. Without the driver it got line 1.
- **Symptom.** wpan's ring opened some 1700 windows a second, because its PHY thread sleeps 100 us at a time. Worst lateness was 110 pairs instead of 7, with a few lost pairs (M, [log](../dev/ring-measurements.md#s3-interrupt-windows-2026-11-15)). Ubertooth's ring opened 32.
- **Fix.** `lib/esp_sdr/Kconfig` turns the option on for SMP builds with the ring, whose cooperative thread then draws none.
- **Check.** No separate check is recorded; `wpan status` prints the windows a second.

### The esp_timer interrupt

- **Problem.** The esp_timer interrupt lands on the CPU that starts the timer. Without the driver the first `esp_sdr_init()` did that, in Ubertooth's main on CPU 1.
- **Symptom.** The PHY's PLL tracking opened a window a second.
- **Fix.** lib/esp_sdr starts the timer at boot, on CPU 0.
- **Check.** No separate check is recorded; `wpan status` prints the windows a second.

## Results

- At 1024-pair units the ring keeps up at 8.5 cycles per pair, with a downsampling sink, against a budget of 15 (M, [log](../dev/ring-measurements.md#s3-unit-size-and-cost-2026-10-12)).
- The worst switch at 1024-pair units came 60 to 137 pairs late, against a limit of 896, and no unit was abandoned over minutes (M, same log).
- An empty sink took 3.05 cycles per pair after a faster downsampling path, against 9.3 before (M, same log). The 802.15.4 driver keeps to 1024-pair units ([why](../modem/ieee802154.md#sending-acks)).

## Further reading

- **Evidence:** [Ring measurements](../dev/ring-measurements.md): the dated runs behind these values.
- **Look up:** [osmosdr](../../apps/osmosdr/README.rst): output rates and measured cycles.

<!-- nav-start -->
Previous: [Gapless receive](rings.md) · Up: [Gapless receive](rings.md) · Next: [ESP32-C6 gapless 80 MS/s](rings-c6.md)
<!-- nav-end -->
