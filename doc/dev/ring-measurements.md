# Ring measurements

<!-- nav-start -->
Previous: [Rate measurements](rate-measurements.md) · Up: [Reference](index.md) · Next: [Channelizer bench and design note](channelizer-measurements.md)
<!-- nav-end -->

Status: current. This log holds the dated bench runs and the addresses behind the ring pages of [Gapless receive](../samples/rings.md): unit sizes, switch lateness, burst gating, the diagnostic-bus rings and the S31 dump ring. The summary comes first, then one entry per run with its setup. The grade of each value is defined in the [Glossary](../glossary.md).

## Summary

| Result | Chip | Value | Grade | Entry |
|---|---|---|---|---|
| Ring CPU cost with a downsampling sink, 1024-pair units | ESP32-S3 | 8.5 cycles per pair (budget 15) | M | [Unit size](#s3-unit-size-and-cost-2026-10-12) |
| Boxcar of 4, default unit | ESP32-S3 | 11.7 cycles per pair, none abandoned in a minute | M | [Boxcar](#s3-boxcar-against-every-4th-pair-2026-11-12) |
| Worst switch lateness | ESP32-S3 | 439 pairs (osmosdr), 65 to 69 (wpan) | M | [Lateness](#s3-switch-lateness-2026-11-24) |
| Burst length that arrives whole | ESP32-C6 | some 50 us (100 us over a switch) | M | [Badge survey](#c6-badge-survey-2026-10-26) |
| Run without an error | ESP32-C6 | 120 s, 9.6 G samples | M | [Badge survey](#c6-badge-survey-2026-10-26) |
| Stream timing | ESP32-C5 | 40 MB/s for 40 s, +0.15 ppm | M | [C5 diagnostic ring](#c5-diagnostic-bus-ring-addresses-and-ablation) |
| Stream timing | ESP32-S31 | 40 to 5 MS/s, 60 s each, 0 ppm | M | [S31 diag16](#s31-diag16-sampling-phase-check) |
| Edge test at 80 MS/s | ESP32-S31 | 22 of 24 boots clean | M | [4+4 bit](#s31-diag16-wide4-mode-2026-11-30) |
| 1 s at 20 MS/s | ESP32-S31 | 19999813 of 20000754 words | M | [Dump ring](#s31-dump-ring-turns) |

## S3 unit size and cost 2026-10-12

XIAO S3 against the C6, for the 802.15.4 ACK:

- At 1024-pair units the ring keeps up: 8.5 cycles per pair, downsampling sink included (budget 15).
- The worst switch came 60 to 137 pairs late (limit 896); no unit was abandoned over minutes.
- With an empty sink the ring took 9.3 cycles per pair before a faster downsampling path (every store reloaded the run state, as the build does not assume strict aliasing) and 3.05 after.

## S3 boxcar against every 4th pair 2026-11-12

Run in Ubertooth. Taking every 4th pair folds the bands 4 MHz above and below the channel onto it, with their noise.

| | Every 4th pair | Boxcar of 4 |
|---|---|---|
| CPU 1, cycles a pair (budget 15) | 8.2 | 11.4 to 12.1 |
| Units of 1024 pairs (64 us) | | 90 % abandoned |
| Units of 2048 pairs (128 us) | | about one abandoned a second |
| Units of 3072 pairs (192 us, the default) | | none abandoned in a minute, at 11.7 cycles a pair |

- The boxcar had first been ruled out as too slow.
- Its passband is centered 4 MHz above the LO, so on this day Ubertooth's LO first moved from 3 MHz above the channel to 5 MHz below it, the channel at +1 MHz. It now sits 4 MHz below, the channel at DC. Taking every 4th pair, the channel lands at +1 MHz from either side.
- The boxcar gained some 3 dB at the edge of sensitivity.

## S3 interrupt windows 2026-11-15

Without `CONFIG_IPI_OPTIMIZE`, Zephyr sends the other CPU an IPI for every thread it makes ready. With the Wi-Fi driver, CPU 1's IPI got line 0 and waited out each run with the MAC. Without the driver it got line 1.

- wpan's ring then opened some 1700 windows a second: its PHY thread sleeps 100 us at a time, worst lateness 110 pairs instead of 7, a few lost pairs.
- Ubertooth's ring opened 32.
- The esp_timer interrupt lands on the CPU that starts the timer. Without the driver the first `esp_sdr_init()` did that (Ubertooth's main, on CPU 1: the PHY's PLL tracking opened a window a second).

## S3 switch lateness 2026-11-24

Worst switch 439 pairs under osmosdr on the XIAO (rx at 250 kS/s and 1 MS/s, 30 s each; 104 in a second run). Under wpan on the DevKitC it was 65 to 69 (about a million units in 60 s). Nearly every unit is at most 7 pairs late.

A limit of 768 ran without a LATE error and left cycles a pair unchanged (osmosdr 14.28 and 13.32, wpan 8.65), so the default stays.

## S3 lateness histogram and capture addresses

- `esp_sdr_ring_late_bin()` maps a lateness to its bin; the update is one `nsau` and an increment where `late_max` is updated, with interrupts masked.
- `wpan status` and `sdr status` print `ring switch lateness, pairs:units: ...` with the empty bins left out. It is not in the USB stats struct, so `esdr_usb stats` still shows only `late max`.


- `DUMP_CTRL` 0x24000 starts the engine on a 16384-pair ring; its write index is at 0x60033d60.
- The switch must come within 2000 pairs (125 us at 16 MS/s) of its threshold.
- Interrupt lines: 0x40 is the tick timer; 0x41 would be the MAC (`wpan status`, `lines`).

## C6 badge survey 2026-10-26

WHY2025 badge, from the P4's MicroPython.

| Activity | Cost |
|---|---|
| Copying a kept sample into staging | about 3.6 cycles |
| Packing to int8 | about 20 cycles, with its slice overheads |
| Estimator windows | 18 % of the CPU |
| Markers into the next block | 9 % of the CPU |

An earlier, undated measurement gave 2.5 cycles to copy, 9 to 13 cycles to pack, 300 to 450 cycles for the window readings with their decisions and 2000 cycles a unit for the markers.

- The link never limited: 1.4 to 4.2 MB/s of its 11 at thresholds from 1.25 to 5 times the baseline.
- A unit (154 us) keeps only what the CPU can copy before its block is reused, about 4000 samples.
- A burst arrives whole up to some 50 us, 100 us when it straddles a switch. The records were at most 91 to 104 us long, their median 26 to 32 us.
- The staging ring (64 KiB of raw words, 205 us at 80 MS/s, as built then) did not limit a single burst. `CONFIG_ESP_SDR_GAPLESS_STAGE_KB` defaults to 48 KiB (154 us) today.
- Only short packets arrived whole: a Bluetooth LE packet of up to some 25 bytes on air, no 802.15.4 frame (an ACK lasts 352 us).
- In the office, with Wi-Fi, no Bluetooth LE packet was decoded; its bursts were nearly all shorter than 64 us.
- The ring ran 120 s (9.6 G samples) without an error. The CPU packs some 1000 samples a unit while kept windows come in, about the link's 11 MB/s.
- At half rate, records got some three times longer (median 70 us against 28).

## C6 staging 2026-10-27

How to raise the maximum burst length.

- The ring uses the lower 64 KiB of SRAM blocks 1 and 2. Their upper halves are two more staging stores: with the staging ring in block 3 that is 176 KiB in all at the default 48 KiB ring (45056 samples, 563 us), 192 KiB with a 64 KiB ring.
- Canary words guard both ends of each half.
- Reading a block while the engine writes it, as upstream's C3 port does, is impossible on the C6: 0.7 % of the words matched, 55 % were its own marker words.
- Further levers, from a survey of the code and not built: a faster copy on the C6, its GDMA, or the dump engine's four-slot mode.

## C6 threshold servo 2026-11-04

`CONFIG_ESP_SDR_GAPLESS_THR_LINK_PCT` (95 %) and `CONFIG_ESP_SDR_GAPLESS_THR_LOST_PCT` (5 %). The share used to be none: a single lost sample raised the threshold. Four 20 s surveys each, taking turns:

| | Samples kept | Abandoned | Bluetooth LE packets |
|---|---|---|---|
| 80 MS/s, none | 21.3 M | 0.98 % | 0 |
| 80 MS/s, 5 % | 37.4 M | 1.11 % | 0 |
| 40 MS/s, none | 42.0 M | 0.14 % | 237 (185 to 285) |
| 40 MS/s, 5 % | 46.1 M | 0.17 % | 289 (254 to 319) |

The link still carried only 34 % and 42 % of its budget: it does not limit, and the 95 % is never reached. Half rate is `DUMP_CTRL` bit 15.

## C5 diagnostic-bus ring addresses and ablation

- Free-running engine: source 15, rate index 0, count `0x1ffff` (17 bits; above 65535 the count never reaches DONE). The pads have output enabled by `esp_rom_gpio_connect_out_signal()` and input enabled.
- `MODEM_DIAG[9:0]` (signal index 106 + lane) is the Q field, `[19:10]` the I field. Eight lanes, each a window of 4 bits (`lsb` to `lsb + 3` and `10 + lsb` to `10 + lsb + 3`), go to `PARL_RX_DATA0..7` (signal index 48).
- The pads toggle at up to 40 MHz: GPIO 0, 1, 3, 4, 5, 7, 10 and 23 (ESPsoup's pads) stay unconnected.
- PARLIO RX: PLL_F240M / 6 = 40 MHz, 8 bits, rising edge, LSB first, soft delimiter, EOF at the ring length. Q nibble in bits 3:0, I nibble in bits 7:4.
- GDMA: AHB channel 0, trigger 9, owner check off; 16 descriptors of 3584 bytes (length field 4095 at most), in the lower half of block 1 (57344 bytes at 0x40820000). The last 8 KiB hold the descriptors and the consumer's buffers. The `osmosdr-serial` image has 144 bytes of RAM margin without the mode.
- Level: a signal above `8 << lsb` counts wraps. At RX gain 60 on a hot link the front end clips; from index 48 up it clips a tone 10 dB below full scale at index 40.

Ablation, with a tone from the C6 present:

- Only the lane word matters: 0x600a9018 = lanes 24 to 27 with bit 24 set. Without bit 24, or with other lane numbers, the bus carries no I/Q.
- The I/Q stays with RUN cleared after the start, with source 0 or 3 instead of 15, with either clock force (`0x600a9c04`, `0x600a0800` bit 2) cleared, or with `0x600a901c` zeroed.
- The selector pair `0x600a9404` and `0x600a9408` reads 0 on the working path.

Results:

- 40 MB/s for 40 s, 0 skipped blocks, +0.15 ppm against the system timer. A byte lost per ring wrap would show as -17 ppm.
- box16 and a third-order CIC: 4.1 to 4.4 CPU cycles per byte at 240 MHz (budget 6.0); with the USB service of `osmosdr-serial`, 5.7.
- The 250 kS/s stream of `osmosdr-serial` ran 60 s with no index jump.

## S31 diag16 sampling phase check

- Pads: GPIO 20 to 25, 36 to 40, 42 to 44, 47 and 48. Upstream's GPIO 33 and 34 are USB-Serial-JTAG's. Not 35, 45, 46 or 49: Q's rms reaches 2.5 times I's whatever the phase.
- Fault: Q's rms reaches 2.5 to 12 times I's, and a value crossing zero comes out around +-34 and +-42. One period of the divider plus one comes 6.25 ns late, half a bus period.
- Detection: with the receiver off (0x20104ddc bit 4 clear) the ADC gives its noise alone, under a step rms. Only Q's zero crossings show the fault, about 85 % of them. At LO 2403, 8160 pairs on a wrong phase show 1235 to 3289 values of 32 and up, the right one none, at every gain tried. The DC depends on the LO (-2.0 on I and +0.85 on Q at 2437).
- Rule: 16 crossings with at most 2 large values decide. I's crossings do not count.
- Over 15 LOs from 2300 to 2800 MHz the check took 5 of 16 starts. 4 passed; one ended in `stats.phase_bad` (`-EIO` with `cfg.phase_required`) and passed on osmosdr's restart. On its own, as at first, the look on air gave up on 3 starts in 24 on a busy channel.
- 60 s at each of 40, 20, 10 and 5 MS/s: no skips, no gaps, 0 ppm against the system timer.
- Frame length field 65535 bytes; the nodes leave a 16-byte hole for a block header.

## S31 diag16 wide4 mode 2026-11-30

`cfg.wide4` (`CONFIG_ESP_SDR_DIAG16_WIDE4`), measured on the CoreBoard with `esp_sdr_diag16_api`.

Mechanism:

- One byte a sample, I[lsb+3:lsb] in the high nibble and Q[lsb+3:lsb] in the low one, 80 MB/s. PARLIO's 16 data lines at 40 MHz take each bit twice: set A (the first 8 pads) through the GPIO input synchroniser's first stage, set B (the last 8) through its first and second, on IO MUX clock PLL_F80M. B is one bus period older and on lines 0 to 7, so memory holds the stream in time order. The pads' drive stays at 0: stronger lines couple into the receiver.
- The synchroniser has two clock edges, and after each boot exactly one is clean.
- A start tries them with dump engine snapshots. A window is a start of PARLIO and the DMA into a stream of 12 KB and a snapshot of 2048 samples, which must be in it bit for bit. 3 clean windows make an edge, 2 with a wrong sample unmake it, and an edge only counts once the whole start went through.
- No clean edge fails the start (`-EIO`; the first snapshot error is in `stats.mode.burst_err`). The wrong edge shows 900 to 1200 wrong samples of 2048 in each window it matches in at all.
- `stats.mode` has the windows taken, clean, dirty and lost, for each edge too (`edge_bad`, `edge_dirty`, `edge_lost`, which a refused start keeps), and where the reference lay in the stream.
- Each window releases the pads, the synchronisers and the IO MUX clock when its test is over, but the one that makes the edge. Whether a fresh enabling gives the same edge each time is not known.
- The tests run at gain 71 (then lower if no bit toggles) so that all 8 lines change on the ADC's noise alone, and the window follows `cfg.lsb` or the level at the run's gain.
- No phase search and no DC servo in this mode (`dc_correct` is `-EINVAL`).
- A window starts the stream and the snapshot 1 ms after the pads and the IO MUX clock are on: with the snapshot right after the PARLIO start, 2 boots of 12 gave no clean edge.

Where the test's stream and snapshot go:

- The snapshot goes to the bank (group 3) where there is one. In the half duplex layout, where group 3 is the stacks', it goes to group 2, the ring's, idle while the test runs.
- The stream goes to the slab in ring position 0 (never the fixed start of the ring: after `esp_sdr_diag16_slab_detach()` that memory can be a consumer's) and, half duplex, to a 14 KB buffer in group 1, which `scripts/tcm_groups.py --hdx` checks to be the first thing there.
- PARLIO is started by the snapshot itself, right before its trigger, with interrupts off and the engine's group taken (the other core stopped, where the group is the CPU's). The reference then lies 1048 to 1051 bytes (13.1 us) into the 12240 bytes of the stream with one core and 1066 to 1072 with two (PARLIO 0.2 us ahead of the trigger there, the pause of the other core in between), over 24 boots of the five layouts (`stats.mode.ref_at_min`, `ref_at_max`, `start_x10us_max`).
- Before that change the hook ran after the trigger with interrupts on in the half duplex layout: PARLIO 1.1 us after it, the reference 950 to 953 bytes in, of the 1024 the engine's own start and the lead give (12.8 us), so 11.7 us to spare in 6 boots. In the other layouts the hook ran before the group was taken, and the SMP pause of the other core lost windows (4 of 8 in one boot), and after them both edges: a start that failed.

Check of the run against a snapshot:

- The start checks the run itself once against a snapshot, before the consumer sees a byte (a boot had 402 of 768 samples wrong after 3 clean windows). With a bank, a snapshot of 768 samples is taken with the ring running, the stream around it copied from the ring's nodes into the bank beyond the snapshot's words, and the snapshot searched for in it as a window does. Not found, or not bit for bit, in 3 tries: `-EIO` (`stats.mode.verify_bad`, 768 when the snapshot was not in the stream at all), which a caller tries again.
- `stats.mode.verified` says it was done. Half duplex has no group for it that the ring's DMA does not use: `verified` is false, and an app knows.
- `esp_sdr_diag16_ring_burst()` (`CONFIG_ESP_SDR_DIAG16_RING_BURST`, off by default, for tests and bring-up) takes such a snapshot from the sink. Half duplex has no bank, and a snapshot into group 2 beside the ring drops the DMA's writes there (1867 of 2048 samples differ), so it goes to group 1, at the start of the receive mode's data, with this core's interrupts off and the other stopped. The ring's descriptors are in group 1, and a descriptor write-back lost is a node the interrupt never counts: the ring stops.
- At 80 MS/s (a node is 51 us) the DMA's descriptor register changes to the next node's once a node, at a time c. Ownership that covers c + 32 us or so kills the ring (3 of 3 tries each with a 5 us snapshot at 28 and 32 us after c, and with an 18 us one from 16 us on); anything that ends before does not.
- The snapshot starts 2 us after c from IRAM code and is 768 samples, 13 us: it ends about 15 us after c, 17 before the DMA's first access. It measures its own ownership; one that ends later than 24 us after c is `-ETIME` and counted (`stats.mode.bursts_late`, the longest in `burst_own_us_max`).
- It does not turn the receiver on (its PHY calls put a gain transient into the ring) and puts the engine's control word back as the diag start left it.
- 1837 snapshots in a 3 s run (one a lap) left the ring as it was (no gap, no skip, no overrun, DMA status clean) in every layout, and the snapshot is found in the stream bit for bit (0 of 768 samples differ).
- It takes group 1 from every other user for those 15 us: not for an app whose receive mode keeps stacks or frames a MAC reads there, unless it holds them still (a caller whose stack is in the group is refused with `-EINVAL`).
- The engine is stopped before it is given the group: the diag setting leaves it running circular over 16383 words with no group, and one that gets a group while it runs writes some 15 words of its own at its index (anywhere in the first 64 KB of group 1) before the snapshot's control writes stop it. This found the sentinel of a stack in `apps/vrt_49_2` (the canary of `test_80_msps_bursts_beside_the_ring`: 140 bytes changed in 1837 snapshots, none now).
- `esp_sdr_diag16_ring_verify()` is the start's check for the layouts without a bank: it takes the snapshot into a scratch of 36 KB and compares it with the ring's nodes (`apps/vrt_49_2` calls it from a thread of its own at every start, with its MAC held for each snapshot; on cb1 it takes 27 to 37 ms with a clean edge, and a wrong edge forced is found out with 313 to 373 of 768 samples differing).

Half duplex and series:

- Half duplex, receive then transmit then receive: the transmit run is the image's with the chain off (no RF): both groups zeroed, the DAC reader playing group 2 for 30 ms. Every start tests the edge again, the one that was clean last first, and does not cache it: the chain on may move the PLL and the LO. The test costs 3 windows when the edge is the last one's (27 ms from the call to the first node) and 5 when it is not (135 ms). A real transmit run with the chain on was not tried, so what the chain does to the edge is untested.
- `esp_sdr_diag16_api` over 15 boots, 7 with the bank and 8 half duplex: the edge is 1 on 6 and 2 on 9 of them, every run is 3 s at 80 MB/s with 0 to 2 ppm/100 against the timer, no gap, no skip, DMA status clean.
- A second series, 24 boots (bank layout 5, with slabs for a consumer 4, half duplex 5, and both cores in the bank layout 5 and the half duplex one 5), each with 12 starts at 80 MS/s, a run against a snapshot beside the ring, 1837 snapshots beside the ring in a 3 s run and, with two cores, the same with the other core busy: 22 clean, 2 not, both half duplex with one core.
- In those 2 the start was refused up to 7 times (no clean edge: windows with 600 to 3400 wrong samples on both edges), accepted starts took 4 to 10 windows, and in one an accepted edge (3 clean windows) was followed by a run that differed from its snapshot in 402 of 768 samples. A start refused is `-EIO` and the next one can succeed (the test starts again, twice at most).
- Such boots are 6 of some 90 of this session (one of them with the old hook, 1 of 6), in both half duplex variants and the bank one, and also with nothing else running on the host. Why, and whether the board's temperature or the pads' wiring has a part, is open.

## S31 VIEWE board pads

- GPIO 41 is not bonded.
- The library's default pads are the RS485 transceiver, the touch controller and the ADC keys here. With GPIO 47 and 48 (the amplifier's enable, the codec's MCLK) Q's top two bits come out late, 1.6 % of them wrong, and no clean phase was found.
- GPIO 2 to 17, the panel's data lines, are clean: `esp_sdr_diag16_api` 11 of 11, 20 MS/s over USB gapless, which leaves the panel dark.
- Lines 12 to 15 of the ring would also leave on `LCD_DATA_OUT_PAD_OUT0..3`, the panel's blue bits. Not tried.

## S31 dump ring turns

- The run gives the writer group 2 for units of 1536 words; the bank's group 3 only while it copies a unit out of group 2.
- A first version marked and checked group 3 as well, and every end matched over 10000 turns. The marks and scans cost the CPU near 4 cycles of the 16 a word it has at 20 MS/s.
- 1 s at 20 MS/s: 19999813 of the 20000754 words its time allows (the rest the unread last unit and the settling start), 10800 turns.
- A turn takes up to 21 us, a fifth of the time. A busy thread on the other core keeps 74 % of its speed.
- A load from TCM stalls its use some 5 cycles at 320 MHz. Copying 2048 words: unrolled with the loads first 2.4 cycles a word, `memcpy` 2.7, a volatile pointer with a masked index 7, storing alone 3, a loop that uses each word as it loads it near 10.
- Up to 312.5 kS/s: the decimator in `cmod/esdr_local.c` takes 12 of the 14.6 CPU cycles a word it has at 250 kS/s. 250 kS/s and below ran 30 to 60 s gapless; 312.5 kS/s restarts some 1.3 times a second. CPU 0 waits about a tenth of the time, and the panel keeps 59 frames a second without an underrun.
- 2 MS/s: the ring captures at 10 MS/s; a third-order CIC of ratio 5 is 2.6 dB down at 500 kHz and folds in what lies 1.5 MHz off 30 dB down. The analog filter keeps out what lies 10 MHz from the center: some 12 dB on the LO's side (its narrowest setting), 28 dB on the other. The LO goes above the center from 2441.75 MHz on. A crystal harmonic every 40 MHz is the exception.
- On the VIEWE board, Bluetooth LE 39 saw 107 wideband bursts in 15 s against 2629 on 37.
- Into a buffer the 2 MS/s stream ran 10 s gapless while CPU 0 idled. With the Pcap detector reading a PSRAM buffer the run restarted 65 times in 5 s, and it collapsed under PSRAM copies on CPU 0.

## Further reading

Use [Gapless receive](../samples/rings.md) for the ring pages these runs support, and [Tuning bench](tuning-measurements.md) for the radio's lock limits.

<!-- nav-start -->
Previous: [Rate measurements](rate-measurements.md) · Up: [Reference](index.md) · Next: [Channelizer bench and design note](channelizer-measurements.md)
<!-- nav-end -->
