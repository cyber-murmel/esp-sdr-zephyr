### Burst edge in an open squelch

2026-11-12, morning. The CONNECT_INDs still missed (about 9 %) matched sniffing's, and the C6's
advertisements, 25 dB weaker, were missed as often (10 to 13 %).

#### The simulator's additions

To look for the demodulator's share, `tools/gfsk_sim.c` got:

- pairs of bursts (`PAIR`: every second burst 150 us after the one before, `PAIRDB` stronger,
  with a carrier offset of its own within `PAIRCFO`);
- the squelch as the modes set it (`SQAUTO`: the floor tracked while always emitting over `LEAD`
  us of noise, plus the margin);
- packets counted as the finder takes them: the access address exactly in the emitted bits, then
  every payload bit. The time stamp comparison counts a sampling instant half a symbol late as
  errors, which the finder never sees.

#### Lumpy noise

- At the board's levels at gain 40 (the C6's advertisements at about -31 dBFS from their RSSI,
  the noise about 20 dB under them, near the 8 bit ring's step) the squelch opens on noise now
  and then: the ring's steps make the noise lumpy.
- A burst that began while it was open was lost when two groups of noise above the gate came
  right before it.
- The gate's run had then passed its second group, the only one where the step up was looked at,
  and the burst was sliced with the phase and levels left by the noise.

#### Fix

Now a group more than 4 times (6 dB) over the smoothed power before it starts the gate's run
over, so the next group decides on an edge as after a pause (`restep` in the reference, in
`groups_c()` and `gfsk_groups.S`; `test_step_up_in_open_squelch`).

#### Result

The simulator over six seeds, LE at -31 dBFS behind the modes' squelch:

| | Before | Step up |
| --- | --- | --- |
| Single bursts, AA not found, 21 / 24 dB | 1.16 / 1.31 % | 0 / 0 |
| An advertisement and a CONNECT_IND 25 dB stronger, 21 dB: first, second lost | 6.67 %, 1.67 % | 0.05 %, 0 |
| The same at 24 dB | 6.82 %, 1.62 % | 0, 0 |
| Acquisitions a burst | 1.1 to 1.35 | 1.2 to 1.5 |

- Nothing changes at 18 dB, where bit errors dominate, or above the ring's steps (-24 dBFS), or in
  the curves always emitting (LE 1e-3 at 14.65 dB, BR at 20.58).
- The bench times it on the same capture within a cycle (always 51 both, behind the squelch 10 to
  11 both).
- On air, sniffing interleaved (four pairs of 8 connections): CONNECT_INDs 29 and 28 of 32, the
  C6's advertisements missed 10.0 and 10.2 %, good packets 12517 against 11996. The gain the
  simulator predicts there (1 to 2 %) is below what 32 connections resolve.
- Following with it caught 15 of 16 and missed 0.6 % of the events, every end of a connection
  caught.

### Cost against the 60-cycle budget

Measured 2026-11-11 with `ubt rx bench` on the XIAO ESP32-S3 with panel (A4CB8FD1D880). The
budget at 4 MS/s is 60 cycles a sample.

- **Full path** (squelch open): 75 cycles a sample with the ring stopped, 77 with it running (no
  memory contention): 23 in the sample loop, 21 in the per group logic, 26 in the slicer (a build
  with `GFSK_PROF`).
- **In the modes** about 100: other threads and interrupts in between, and the start of each
  opening.
- **Behind the squelch** the modes average 20 to 35 cycles a sample, but a busy channel keeps the
  squelch open for long stretches (9 to 16 % of the time on channels 37 and 38 here), longer than
  the 2 ms ring absorbs.
- **IRAM.** The slicer, the per group logic and the sample loop run from IRAM. Moving the first
  two there took the full path from 137 to 103 cycles a sample in the modes; 1.4 KB of internal
  RAM below the ring banks are left.

### Fitting the budget

From 2026-11-11, evening: the demodulator is to fit its 60 cycles a sample without changing a
single decision.

#### Bit-exact reference

- `src/gfsk_ref.c` is the demodulator of the following measurements, frozen
  (`CONFIG_APP_UBERTOOTH_GFSK_REF`, default on; in flash, its state in PSRAM).
- `gfsk_demod.c` has to emit the same symbols (time, bit, power) and keep the same level, noise
  floor and horizon for the same input pushed in the same pieces.
- `ubt rx bench <mhz>` runs both on 4 ms of the stream, always emitting and behind a squelch
  (floor + 14), in pushes of 256 samples and of random sizes, and reports the first difference.
- `tests/unit/ubertooth_demod` does the same on synthetic streams ([Testing](../../dev/testing.md)).
- Changes to the algorithm come later, one at a time, priced with `tools/gfsk_sim.c`.

#### The reader

The ring keeps 8 bits a sample, and the session's reader widened every chunk to int16 for the
demodulator, some 22 cycles a sample that no log counted.

- `ubt_radio_rx_read8()` copies the 8 bit planes as they are, with 48 samples of history in front
  for the demodulator's filter, which reads them directly.
- The copy is a word loop, not the S3's ROM `memcpy` ([Chip notes](../../dev/chips.md)).

| | Before | After |
| --- | --- | --- |
| Reader, bench | 22 cycles a sample | 5 |
| Reader, in the modes | 30 | 9 |
| Full path, bench | 75 to 77 | 75 to 77 |
| Samples lost sniffing on channels 37 / 38 (15 s runs, the images alternating, two rounds) | 45 / 49 % | 38 / 42 % |
| Packets with a good CRC, same runs | | 40 % more |

#### Rewrites in C

- What did not help: the per group logic and the slicer rewritten in C (their state in locals,
  two or three passes over a batch, a slicer working in segments). All bit-exact, none faster.
- The code runs at about one instruction a cycle (some 95 instructions a group in the per group
  loop): the cost is the number of instructions, not stalls or spills.
- The next step inside the demodulator was the vector unit for its front end, or assembly.
- The bigger cost was outside the demodulator, in USB polls and the instruction cache:
  [ubertooth internals](../../apps/ubertooth-internals.md).

#### The vector unit

2026-11-11, night. The channel then sat at +1 MHz, and the front end's FIR was the derotating
filter described here; since 2026-11-12 the vector kernels compute the plain sum of 4
([The move](#the-move)).

- **Reader.** The reader's copy runs on the unit: two 128-bit loads and stores a step, interrupts
  locked for its 0.2 us, as for the spectrum analyzer's FFT. 1 cycle a sample, from 5 on the bench
  and 6 in the modes.
- **Cycle counter.** The session's statistics read the CPU's own cycle counter (the mode thread is
  pinned to CPU 0) instead of `k_cycle_get_64()`, which reads the system timer under a spinlock,
  some 1.7 % of CPU 0.

#### Front-end planes

- **Planes.** The demodulator's front end works on planes computed ahead of the paths
  (`src/gfsk_pie.S`; the same in C in `gfsk_demod.c` for the host tests and for an input not laid
  out as the unit needs).
- **FIR plane.** The FIR's output z for a stretch of the push, in two passes: u = x - x[n-2] per
  plane, then z_i = u_i - u_q[n-1] and z_q = u_q + u_i[n-1].
- **Discriminator plane.** While the full path runs, the discriminator x 256, its 32-bit products
  joined from the low and high halves of `EE.VMUL.S16`.
- **What stays scalar.** The sample loop keeps the running sum and the group power; the closed
  path reads z instead of the FIR of every fourth sample. The running sum stays scalar: the unit's
  adds saturate, the sum wraps.
- **History.** The input history grew to 80 samples (the plane's block holding the loop transmit's first
  sample, and the block before it the unit reads).
- **Check.** `ubt rx bench` checks the planes against C on 8 random and extreme blocks (0 samples
  differ) and still finds every symbol of the reference.

| | Sample loop, bench | Full path, bench | In the modes, open / closed |
| --- | --- | --- | --- |
| Before | 23 cycles a sample | 75 to 77 | 74 / 12 |
| The FIR on the unit | | 68 to 70 | 67 / 10 |
| The discriminator too | 8 | 65 to 67 | 62 / 10 |

#### Slicer in assembly

The slicer, once a burst is acquired, went to assembly (`src/gfsk_slice.S`; C keeps the
acquisition and the flushes).

- The C kept every value in memory around the symbol stores (char stores alias everything) and
  spilled, some 100 instructions a symbol.
- The assembly keeps the levels and the early/late sums in registers and reads the ring window
  off one address; the one symbol in 32 whose window wraps the ring's end masks each index.
- It aligns the cursor to the sampling phase only when the phase changed.
- `ubt rx bench` runs it against the C on 4000 random states (cursor, levels, early/late sums and
  count, rings that wrap 32 bits, a full output): none differs.
- The slicer went from 26 to 19 cycles a sample, the full path from 67 to 59 on the bench (within
  the 60 for the first time), in the modes from 62 to 57 to 59 open.

#### Group logic in assembly

The per group logic then went to assembly too (`src/gfsk_groups.S`, reading the demodulator's
fields in place at offsets `gfsk_demod_off.h` lists and `gfsk_demod.c` checks).

- Both kernels were tuned: zero-overhead loops, the configuration in a register of flags, the
  slicer's state in place, the common path falling through.
- `ubt rx bench` runs each against its C on 4000 random states: none differs.

| | Sample loop | Per group logic | Slicer | Full path, bench | In the modes, open |
| --- | --- | --- | --- | --- | --- |
| Before the vector unit | 23 | 21 | 26 | 75 to 77 | 74 |
| Now | 8 | 17 | 16 to 17 | 50 to 52 | 53 to 55 |

In a quieter room (16 to 29 % of the samples open on channels 37 and 38, 45 to 105 advertisers)
no sample was lost; in the office before, with the copy and the FIR on the unit, 5 to 10 %.

#### Long runs

Long runs showed what short ones did not: in long stretches of open squelch the full path, the
finder and USB together came to a little over the 60 cycles. The measurements, and the two changes
that halved the loss (the slicer's assembly before acquisition among them), are in
[ubertooth internals](../../apps/ubertooth-internals.md).

### Status

- The demodulator's full path fits CPU 0's budget: about 53 of 60 cycles a sample open, 10
  closed.
- With the channel at DC the demodulator sits 0.6 dB from the simulator's genie (LE); the gap is
  its timing and estimation, not its structure.
- Not done: the demodulator's timing and estimation.
- The status of the app as a whole is in [ubertooth internals](../../apps/ubertooth-internals.md).

