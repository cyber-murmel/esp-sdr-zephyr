# Transmit stream: board findings

<!-- nav-start -->
Previous: [Transmit stream: the library](txs-library.md) · Up: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Next: [Transmit stream: network protocol and Soapy](txs-network.md)
<!-- nav-end -->

Status: built; the findings are from the transmit mode of the board app. This page holds what the board app's transmit mode showed on the board and what the app does about each finding. Read it before you change how the app handles the stream. It belongs to [Transmit stream library (lib/esp_sdr/src/txs)](txs.md).

## Board findings and what the app does about them (the transmit mode of apps/vrt_49_2)

- **The ownership write and the `stale_words` of one word per flip.** The statistic is an artefact
  of the model, not words the DAC played twice. The flip records `p.last = tw + write_lat` (the
  counter at the write plus the latency) and aims at `due - write_lat`: the two cancel, so what is
  left of a flip's lateness is the spin's granularity (0 to 15 cycles, less than a word at 20 MS/s
  with 16 cycles a word), which the account shows as one word. The CPU can not see when the DAC
  switches group, so there is no "real stale word" to count; `tx cfg lat 60, 66, 70, 76` (the write
  takes 59 to 94 cycles, mean 61 to 72) gave identical counters. The app still measures the write
  before each start (64 writes of the value already there) and aims by the mean; `tx cfg lat N`
  fixes it. The `slack` counter (a flip within `tol` words) therefore says little: read `late`
  (beyond `tol`) and the worst flip's breakdown.
- **A flip a few words late** (spin exit up to 249 cycles) came from the loop: a turn did a pull
  (parse, 500 to 1500 cycles) and then a fill step, but the lock lead only covers one step. A turn
  does one thing, a step or a pull, since the position is updated again after the status and
  statistics publishes of that turn (before it, the poll and the fit ran on the position from before
  them, and the publishes cost a few thousand cycles). The stats keep the worst flip: its index,
  time, where the lateness arose (entered past the open spin's start: a step overran; open spin
  ended late: an interrupt on CPU 1; lock late) and the turn before it. The read back (`verify`) does
  32 words a turn.
- **The first window** starts at a multiple of 351 words (the injector's payload is prepared once):
  the words before it are counted apart (`align_gap`), `lost` is what follows.
- **An underrun** is classified when the window closes short: packet words waiting (the fill was too
  slow; the oldest one's age tells arrival late or processing slow), a packet in the ring not taken,
  or nothing there (lost, or not sent yet). Loss does not make a fill late.
- **Reorder**: the injector waits for as many free buffers as the batch has packets (it dropped the
  packets it could not get a buffer for before). That changed nothing in the counts: the late words
  of a `reorder 4` run were identical to those before (9,658,116), so the wait for free buffers
  was not their cause, and the cause is not known. The cursor recovers reordered packets
  (`test_real_config_reorder`); what is left unrecovered in the model is the batches that complete
  within a margin of the flip.
- **Ready words** (`word32` at 2 mod 4): the plain loop cost 9 cycles a word (a load, a shift pair
  and a store each time, with the TCM's load to use stall); now four words a turn with the loads
  first, and a PIE copy (`txs_pie_copy`, 8 words a turn) in the pie set.

### Measured 2026-11-25: the dump engine and its groups

What the design above rests on, measured with a probe before the app was built, on a CoreBoard. Each
item says whether it ran with RF off or on air; on air always means the lowest amplitude (4 of 511) at
2437 MHz in a shielded facility, a second board as the receiver. The probe is `rfprobe`'s `probe dma31`
(`own`, `grp rf|seq|wrap|exp|pie|bs`), built with `-DEXTRA_CONF_FILE=dma31-small.conf` (the image stays
below group 1) and, for the SMP and PIE steps, `"dma31-small.conf;dma31-smp.conf"`. It is not built by
main: the code is kept at the git tag `archive/s31-dma` (`git show archive/s31-dma:<path>`, paths
`apps/rfprobe/src/dma31_ext.c`, `dma31.c`, `pie_expand.S`, and `apps/rfprobe/tools/repack8.bsasm`). What a
DMA can and cannot do for the TX register is in
[DMA chains](dma-chains-levers.md#s31-measured-2026-11-25-no-dma-route-to-the-tx-register), the BitScrambler
repack in [its section](dma-chains-experiments.md#the-s31-bitscrambler-repack) there.

- **The ownership bits are word-interleaved, not blocks** (`own`, RF off). The eight bits of `0x00ff0000` in
  `HP_SYSTEM_TCM_DATA_DUMP_CTRL` (group 2; `0x0000ff00` is group 1, `0xff000000` group 3) do not free
  16 KiB blocks. Bit k frees the word i of the group where `i mod 8 = k`, over the whole 128 KiB (one
  bit frees 512 of the 4096 words of a 16 KiB block). Clearing a bit takes 63 cycles, giving it back 64.
  A word the CPU stores to while its bit is owned is dropped (256 of 256 stores did not stick); a
  freed word reads back as the CPU wrote it. The engine needs all eight bits while it plays, so refilling
  by ownership behind the play position is not possible (a cycle exact refill bank by bank was not
  tried). `DUMP_MODE` is static (read twice 10 us apart, the same value): the engine's position cannot
  be read, hence the model of `txs_pos.h`. The DONE flag of a finite pass of 32768 words rises after
  524.3k cycles at 20 MS/s with group 1, with group 2 and with nothing owned alike, so it proves nothing
  about what the engine plays.
- **The reader follows the ownership register to another group.** RF off: writing `0x0000ff00` while it
  plays group 2 gives group 1 to the engine, the CPU's reads and writes of group 1 stop working and group 2
  is the CPU's at once; the loop goes on. On air, `probe dma31 grp rf 20 1500 4 8`: tone A (+1.25 MHz) in
  group 2, tone B (+2.5 MHz) in group 1; the receiver sees A, then B with A 40 to 50 dB down, then A
  again. One snapshot in the B stage showed A and B together, not explained (interference at the
  receiver?). This is the flip the loop and the rules above build on (`FLIP`, the window
  `[next, next + 32768)`, the ownership write at the due time).
- **The index continues across the flip** (`grp seq`, on air, 20 MS/s): the new group plays from the same
  ring offset. The tones have whole cycles per 1024 words, so a clean flip leaves no phase step: measured
  0.01 to 0.02 rad, with a dip of about 0.05 us (one word) in the snapshot with a clean flip. A flip
  that streams (variant c: the released group refilled with a tone of another frequency for its next turn)
  was heard at 20 and 40 MS/s, the frequency stepping at every flip by 39 kHz (20 MS/s) and 78 to 80 kHz
  (40 MS/s), as designed. The ownership store alone takes 34 to 39 cycles (the app's own measurement before
  each start, 59 to 94, is above).
- **Flip counts.** `grp seq 20 60000 4 c` and `grp seq 40 2000 4 c`, on air, the refill a copy of ready words (about 2.5
  cycles a word: 41k cycles for a half ring of 16384 words, 16 % of a core at 20 MS/s and 31 % at 40; not
  the cost of real input): 60 s at 20 MS/s 73,242 flips, 0 late; 2 s at 40 MS/s 4,882 flips, 0 late
  refills but one flip 60k cycles late (unexplained; interrupts were open between flips). `grp wrap`, RF
  off, whole group flips at the wrap on a pinned CPU 1 thread (cooperative): 10 min each, 20 MS/s 366,210
  flips and 40 MS/s 732,421 flips, 0 late (more than 2 us), worst lateness 13 cycles, worst ownership
  write 51, worst refill 83k cycles of a 262k cycle group pass at 40 MS/s.
- **Group 3 was not tried on air.** It holds ROM data (`0x2F07F944` PHY table, `0x2F07FA2C` delay,
  `0x2F07FFBC` cache writeback): owning it crashes flash, PHY and panel calls, so a test with group 3
  owned must run from IRAM with interrupts off and the other core parked, for a short time. An earlier
  run with `0xff000000` owned (2026-11-08, a log) shows only the DONE flag, which proves nothing as above,
  so "group 3 never plays" is not established. If a test comes, group 1 goes first and group 3 last.
  The app flips groups 1 and 2, keeps its image in group 0 and its buffers in the part of group 3 below
  the ROM data (the RAM bullet of [Board side](txs-board-side.md#board-side-appsvrt_49_2)).
- **Expansion of 8+8 bit samples to DAC words** (`grp exp` and `grp pie`, RF off, interrupts off; source
  in group 3, destination group 1, the engine looping on group 2 meanwhile, at 20 MS/s unless the step's
  argument says 40: which one the numbers were taken at is not recorded; `grp exp` runs 4096 samples 64
  times, `grp pie` 16384 samples 16 times; a sample has 16 cycles at 20 MS/s and 8 at 40; the scalar
  rows and the PIE rows (0 of 16384 words) had no wrong word):

  | Kernel | Cycles a sample | Of one core at 20 / 40 MS/s |
  | --- | --- | --- |
  | scalar, a sample at a time | 8.27 | 52 % / 103 % |
  | scalar, two samples a 32 bit load | 7.76 | 49 % / 97 % |
  | scalar, four samples a loop pass | 7.51 | 47 % / 94 % |
  | table lookup | 15.5 | 97 % / 194 % |
  | scalar (two a load) on both cores, half each | 3.89 wall | 24 % / 49 % of each |
  | PIE on CPU 1, source 0 mod 4 | 2.00 | 12.5 % / 25 % |
  | PIE on CPU 1, source 2 mod 4 | 2.37 | 15 % / 30 % |

  So scalar code does 20 MS/s at half a core and cannot do 40; the PIE repack does 40 MS/s in about a
  quarter of CPU 1 (33 PIE instructions per 16 samples in the probe; main's `txs_pie.S` follows it).
  A payload in a frame buffer sits at 2 mod 4. The PIE registers are not saved by the context
  switch, so the kernel runs only in the pinned CPU 1 thread, and it needs Espressif's assembler
  (`riscv32-esp-elf-as`, `xespv2p2`; Zephyr's toolchain does not know the extension). In `vrt_49_2`
  (internal injector, RF off, first PIE series) a 702 word packet took 2,753 cycles at 20 MS/s and
  3,030 at 40 MS/s with the PIE kernel, against 7,120 with the scalar `fast` one (the figure under
  "Kernel" in [Board side](txs-board-side.md#board-side-appsvrt_49_2)).

## The end of a run, and what is off when

- The **engine** (DAC trigger) is turned off by whoever ends the run first: the flip thread at its
  end for every reason (stop now, drain, missed, hang passes, an early failure), the deadman for a
  thread that does not. The **chain** is turned off by the control thread (the main thread) next, then
  the deadman's timer, then the injector (200 ms, then aborted), then, for a deadman stop, the flip
  thread is aborted: the report comes before the abort, because the abort of a thread spinning with
  interrupts locked (`tx hang lock`) waits for it and may not return; the state stays "ended" and a
  new start is refused (-EBUSY) until a reset.
- `esp_sdr_replay_start()` leaves `esp_sdr_lock` (a mutex) owned by the caller until
  `esp_sdr_replay_stop()`: both run on the control thread. A stop from another thread fails to
  unlock (-EPERM, now logged) and leaves the lock with the starter. Outside this app the same pair
  is used by `tests/bench/rfprobe` and `apps/micropython/cmod/esdr_local.c` (and the loop transmit API test).
- A buffer is on the ring, or on the ring and the flip thread's list for the instructions of a hand
  over, or on the list; `tx_drop()` takes it out of the list before it is released, so the abort at
  any instruction leaks at most one buffer and never releases one twice (the flush at the end
  releases each buffer once).
- The RF gate (`tx tone ... rf`): the library's tuned frequency and LO offset, not what `tx init`
  last succeeded at, with the tone on both sides of the carrier (k x rate / 351) and a guard of 1 MHz
  from 2400 and 2483.5 MHz (`txs_limits.h`, tested). `tx init` clears its record before it tunes.

The other pages of this set: [Transmit stream: the library](txs-library.md), [Transmit stream: network protocol and Soapy](txs-network.md) and [Transmit stream: the board side](txs-board-side.md).

<!-- nav-start -->
Previous: [Transmit stream: the library](txs-library.md) · Up: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Next: [Transmit stream: network protocol and Soapy](txs-network.md)
<!-- nav-end -->
