# ESP32-S31 diagnostic-bus ring

<!-- nav-start -->
Previous: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) · Up: [Gapless receive](rings.md) · Next: [Transmit](transmit.md)
<!-- nav-end -->

This page is one of the rings of [Gapless receive](rings.md); the others are [ESP32-S3 ring](rings-s3.md), [ESP32-C6 gapless 80 MS/s](rings-c6.md), [ESP32-S31 dump-engine ring](rings-s31-dump.md) and [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md).

`esp_sdr_diag16_*()` (`esp_sdr_diag16.h`, `CONFIG_ESP_SDR_DIAG16`):

- The modem's diagnostic bus carries I[9:2] and Q[9:2], looped through 16 pads into PARLIO, into
  an AXI GDMA ring in TCM.
- 60 s at each of 40, 20, 10 and 5 MS/s: no skips, no gaps, 0 ppm against the system timer.
- Lower rates are every n-th sample, so 10 and 5 MS/s alias under a 13 MHz floor of the low-pass
  ([Filters](../radio/filters.md)).

## diag16 into USB blocks

- The ring's nodes leave a 16-byte hole for a block header, with snapshot 16.
- A frame ends mid-ring: its length field holds 65535 bytes, less than the ring, and nothing is
  lost there.
- In [osmosdr_hs](../../apps/osmosdr_hs/README.rst) the nodes are blocks of the wire format with
  the header left out. The app writes the header into the hole in front of the samples and copies
  eight blocks at a time into the memory USB reads.

## Pads

- The pads are GPIO 20 to 25, 36 to 40, 42 to 44, 47 and 48.
- Upstream's GPIO 33 and 34 instead of 47 and 48 are USB-Serial-JTAG's, so that port would go away
  while streaming.
- Not 35, 45, 46 or 49: lines on them come out mixed with others, so Q's rms reaches 2.5 times I's
  whatever the phase.

## Sampling phase

Upstream does not handle this.

### Problem

- PARLIO's clock comes from 160 MHz and the bus runs at 80 MHz, so about one start in two samples
  the bus on its edge, at every rate and on either clock edge.
- Some lines then take the next sample's bit, Q's bits 5 and 3 above all. Under signal Q's rms
  reaches 2.5 to 12 times I's, and a value crossing zero comes out around +-34 and +-42.
- Restarting the divider nearly always lands on the same phase. One period of the divider plus one
  comes 6.25 ns late, half a bus period, which moves it about every other time.

### Detection

- `esp_sdr_diag16_run()` looks first with the receiver off (`0x20104ddc` bit 4 clear), where the
  ADC gives its noise alone, under a step rms, whatever is on the air.
- Only Q's zero crossings show the fault, about 85 % of them. At LO 2403, where the DC is near
  zero, 8160 pairs on a wrong phase show 1235 to 3289 values of 32 and up, the right one none, at
  every gain tried.
- The DC depends on the LO, though (-2.0 on I and +0.85 on Q at 2437), and a look with Q on one
  side of zero proves nothing.
- So it then looks with the receiver on, at gains where Q crosses, in moments with nothing on the
  air: a Wi-Fi frame hides the wrong values.

### Decision rule

- 16 crossings with at most 2 large values decide.
- I's crossings do not count.

### Results

- Over 15 LOs from 2300 to 2800 MHz the check took 5 of 16 starts. 4 passed; one ended in
  `stats.phase_bad` (`-EIO` with `cfg.phase_required`) and passed on osmosdr_hs's restart.
- On its own, as it was at first, the look on air gave up on 3 starts in 24 on a busy channel.

## diag16 at 80 MS/s, 4+4 bit

`cfg.wide4` (`CONFIG_ESP_SDR_DIAG16_WIDE4`, measured 2026-11-30 on the CoreBoard, `esp_sdr_diag16_api`):

- One byte a sample, I[lsb+3:lsb] in the high nibble and Q[lsb+3:lsb] in the low one, 80 MB/s:
  PARLIO's 16 data lines at 40 MHz take each bit twice, set A (the first 8 pads) through the
  GPIO input synchroniser's first stage and set B (the last 8) through its first and second, on
  IO MUX clock PLL_F80M. B is one bus period older and on lines 0 to 7, so memory holds the
  stream in time order. The pads' drive stays at 0: stronger lines couple into the receiver.
- The synchroniser has two clock edges, and after each boot exactly one of them is clean. A start
  tries them with dump engine snapshots (the other path from the same modem word, no pads, no
  PARLIO): a window is a start of PARLIO and the DMA into a stream of 12 KB and a snapshot of 2048
  samples, which must be in it bit for bit; 3 clean windows make an edge, 2 with a wrong sample
  unmake it, and an edge only counts once the whole start went through (the one the next start
  tries first). No clean edge fails the start (`-EIO`, whatever the snapshots said: the first snapshot
  error is in `stats.mode.burst_err`). The wrong edge shows 900 to 1200 wrong samples of 2048 in
  each window it matches in at all. `stats.mode` has the windows taken, clean, dirty and lost
  (reference not found), for each edge too (`edge_bad`, `edge_dirty`, `edge_lost`, which a refused start
  keeps), and where the reference lay in the stream.
- Each window releases the pads, the synchronisers and the IO MUX clock when its test is over, but the
  one that makes the edge: the run is that window's setting, not another go at enabling the clock and the
  stages (the edge is a property of that setting; whether a fresh enabling is the same each time is not known).
- The tests run at a high gain (71, then lower if no bit toggles) so that all 8 lines change on
  the ADC's noise alone, and the window follows `cfg.lsb` or the level at the run's gain.
- Where the test's stream and snapshot go: the snapshot to the bank (group 3) where there is
  one, and in the half duplex layout, where group 3 is the stacks', to group 2, the ring's, idle
  while the test runs; the stream to the slab in ring position 0 (never the fixed start of the
  ring: after `esp_sdr_diag16_slab_detach()` that memory can be a consumer's) and, half duplex, to
  a 14 KB buffer in the receive mode's data, group 1, which `scripts/tcm_groups.py --hdx` checks
  to be the first thing there.
- PARLIO is started by the snapshot itself, right before its trigger, with interrupts off and the
  engine's group taken (the other core stopped, where the group is the CPU's): nothing can come
  between the two. The reference then lies 1048 to 1051 bytes (13.1 us) into the 12240 bytes of
  the stream with one core and 1066 to 1072 with two (PARLIO 0.2 us ahead of the trigger there,
  the pause of the other core in between), over 24 boots of the five layouts (`stats.mode.ref_at_min`,
  `ref_at_max`, `start_x10us_max`). Before that change the hook ran after the trigger with
  interrupts on in the half duplex layout: PARLIO 1.1 us after it, the reference 950 to 953 bytes in,
  of the 1024 the engine's own start and the lead give (12.8 us), so 11.7 us to spare in 6 boots: an
  interrupt that was pending when they came back on and ran longer than that would have cost the
  window. In the other layouts the hook ran before the group was taken, and the SMP pause of the other
  core, which waits for it to take its interrupt, lost windows then (4 of 8 in one boot), and after
  them both edges: a start that failed.
- No phase search and no DC servo in this mode (`dc_correct` is `-EINVAL`).
- A window starts the stream and the snapshot 1 ms after the pads and the IO MUX clock are on:
  with the snapshot right after the PARLIO start, 2 boots of 12 gave no clean edge (windows that did
  not match at all, or on 1700 of 2048 samples, on the clean edge too).
- The start checks the run itself once against a snapshot, before the consumer sees a byte (a boot had 402
  of 768 samples wrong after 3 clean windows, which are at the test's window and gain): in the layouts with
  a bank a snapshot of 768 samples is taken there with the ring running, the stream around it copied from
  the ring's nodes into the bank beyond the snapshot's words, and the snapshot searched for in it as a window does;
  not found, or not bit for bit, in 3 tries: `-EIO` (`stats.mode.verify_bad`, 768 when the snapshot was not in the
  stream at all), which a caller tries again.
  `stats.mode.verified` says it was done. Half duplex has no group for it that the ring's DMA does not use
  (below): `verified` is false, and an app knows.
- `esp_sdr_diag16_ring_burst()` (`CONFIG_ESP_SDR_DIAG16_RING_BURST`, off by default, for tests and
  bring-up) takes such a snapshot from the sink. Where there is a bank, to it. Half duplex has none,
  and a snapshot into group 2 beside the ring drops the DMA's writes there (the stream has a hole where the
  snapshot is: 1867 of 2048 samples differ), so it goes to group 1, at the start of the receive mode's data, with
  this core's interrupts off and the other stopped: the CPUs' and the DMA's accesses to a group the engine
  owns fail, and the ring's descriptors are in group 1. A descriptor write-back lost is a node the interrupt
  never counts, and the ring stops. Measured at 80 MS/s (a node is 51 us): the DMA's descriptor register
  changes to the next node's once a node, at a time c; ownership that covers c + 32 us or so kills the ring
  (3 of 3 tries each with a 5 us snapshot at 28 and 32 us after c, and with an 18 us one from 16 us on), anything
  that ends before does not. The snapshot starts 2 us after c from IRAM code (nothing but the wait for the change,
  the 2 us and the engine's own snapshot between c and the trigger) and is 768 samples, 13 us: it ends about 15 us after c, 17
  before the DMA's first access. It measures its own ownership, and one that ends later than 24 us after c is
  `-ETIME` and counted (`stats.mode.bursts_late`, the longest in `burst_own_us_max`). It does not turn the
  receiver on (its PHY calls put a gain transient into the ring) and puts the engine's control word back as
  the diag start left it. 1837 snapshots in a 3 s run (one a lap) left the ring as it was (no gap, no skip, no
  overrun, DMA status clean) in every layout, and the snapshot is found in the stream bit for bit (0 of 768
  samples differ). It takes group 1 from every other user for those 15 us and measures the DMA's timing of
  one board: not for an app whose receive mode keeps stacks or frames a MAC reads there, unless it
  holds them still (a caller whose stack is in the group is refused with `-EINVAL`). The engine is stopped
  before it is given the group: the diag setting leaves it running circular over 16383 words with no group, and
  one that gets a group while it runs writes some 15 words of its own at its index (anywhere in the first 64 KB of
  group 1) before the snapshot's control writes stop it, which found the sentinel of a stack in `apps/vrt_49_2`
  (the canary of `test_80_msps_bursts_beside_the_ring`: 140 bytes changed in 1837 snapshots, none now). From any thread while the
  run goes, one snapshot at a time. `esp_sdr_diag16_ring_verify()` is the start's check of the run for the layouts
  without a bank: it takes the snapshot this way into a scratch of 36 KB and compares it with the ring's nodes
  as the start does (`apps/vrt_49_2` calls it from a thread of its own at every start, with its MAC held
  for each snapshot; on cb1 it takes 27 to 37 ms with a clean edge, and a wrong edge forced is found out with
  313 to 373 of 768 samples differing).
- Half duplex, receive then transmit then receive: the transmit run is the image's with the
  chain off (no RF): both groups zeroed, the DAC reader playing group 2 for 30 ms. Every start
  tests the edge again, the one that was clean last first, and does not cache it: the chain on
  may move the PLL and the LO, the test costs 3 windows when the edge is the last one's (27 ms from the call to the first
  node, measured by the `esp_sdr_diag16_api` test and by `apps/vrt_49_2` on cb1) and 5 when it is not (135 ms), and the
  transmit switch takes longer than that anyway. A real transmit
  run, the chain on, was not tried: this work keeps the RF off, so what the chain does to the edge is
  untested.
- `esp_sdr_diag16_api` over 15 boots, 7 with the bank and 8 half duplex: the edge is 1 on
  6 and 2 on 9 of them, every run is 3 s at 80 MB/s with 0 to 2 ppm/100 against the timer, no gap,
  no skip, DMA status clean.
- A second series, 24 boots (the bank layout 5, with slabs for a consumer 4, half duplex 5,
  and both cores in the bank layout 5 and the half duplex one 5), each with 12 starts at
  80 MS/s, a run against a snapshot beside the ring (0 of 768 samples differ), 1837 snapshots beside the
  ring in a 3 s run, and, where there are two cores, the same with the other core busy: 22 clean, 2
  not, both half duplex with one core. In those the start was refused up to 7 times (no clean edge:
  windows with 600 to 3400 wrong samples on both edges), accepted starts took 4 to 10 windows, and in
  one an accepted edge (3 clean windows) was followed by a run that differed from its snapshot in 402
  of 768 samples. A start refused is `-EIO` and the next one can succeed (the test starts again, twice
  at most, and says so); the live check finds what a start accepted. Such boots are 6 of
  some 90 of this session (one of them with the old hook, 1 of 6), in both half duplex variants and the
  bank one (the earliest of them before the pause of the other core was moved), and also with
  nothing else running on the host; why, and whether the board's temperature or the pads' wiring has a
  part, is open.

## VIEWE board

- GPIO 41 is not bonded.
- The library's default pads are the RS485 transceiver, the touch controller and the ADC keys here.
  With GPIO 47 and 48 (the amplifier's enable, the codec's MCLK) Q's top two bits come out late,
  1.6 % of them wrong, and no clean phase was found.
- GPIO 2 to 17, the panel's data lines, are clean: `esp_sdr_diag16_api` 11 of 11, 20 MS/s over USB
  gapless, which leaves the panel dark.

### The ring or the panel

- Every run resets the whole AXI GDMA group. That takes the panel's channel off the LCD, leaves the
  ring's pads undriven and, on these pads, drives the panel's data lines.
- The panel then gets no pixels until a reboot, so `esp_sdr_diag16.c` refuses to build with the
  panel driver.
- Lines 12 to 15 of the ring would also leave on `LCD_DATA_OUT_PAD_OUT0..3`, the panel's blue bits.
  Not tried.

<!-- nav-start -->
Previous: [ESP32-C5 diagnostic-bus ring](rings-c5-diag.md) · Up: [Gapless receive](rings.md) · Next: [Transmit](transmit.md)
<!-- nav-end -->
