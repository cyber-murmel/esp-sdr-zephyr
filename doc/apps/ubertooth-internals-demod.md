# ubertooth internals: demodulator studies

<!-- nav-start -->
Previous: [ubertooth internals: design](ubertooth-internals-design.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [ubertooth internals: demodulator bugs and bench logs](ubertooth-internals-bugs.md)
<!-- nav-end -->

The design note of the GFSK demodulator and modulator of [ubertooth](../../apps/ubertooth/README.rst): stages, studies and the cycle budget. The summary is in [GFSK and Bluetooth LE](../modem/gfsk.md); the dates and bugs are in [demodulator bugs and bench logs](ubertooth-internals-bugs.md).

Results are {term}`measured` (M) unless marked D (simulated). The simulator `tools/gfsk_sim.c` prices the demodulator against an ideal receiver, the genie.

## Signal at the demodulator

The demodulator reads the ring's 4 MS/s stream, decimated by the ring's sums of 4 ([Decimation by four](../samples/rings-s3.md#decimation-by-four)), from an 8-bit sample ring. The wanted channel sits at DC in that stream: the LO is 4 MHz below it ([Tuning](../radio/tuning.md#lo-placement), [The channel at DC](#the-channel-at-dc)).

### Stages

1. **Mid-step read.** The demodulator reads each 8 bit sample at the middle of the floor's step that stored it, x + 1/2. In the sum of 4 that is a constant 2; the reference gets (x << 6) + 32. So no bias sits on the channel.
2. **Filter.** A plain sum of 4 samples, in the reference, its C and the vector kernels alike. It puts nulls on every multiple of 1 MHz from the channel. For BR the neighbors at ±1 MHz fall into them, for LE those at ±2 MHz.
3. **Discriminator.** Im(z conj z[n-2]) over 2 samples. The cross product weighs each phase step by the power.
4. **Sample loop and groups.** The sample loop keeps the running sum and the group power. The per group logic holds the squelch and the gate for the burst edge (`s_gate`, set by `gfsk_demod_set_squelch()`). The gate is explained under [Burst edge in an open squelch](#burst-edge-in-an-open-squelch), the squelch floor in the [log](ubertooth-internals-bugs.md#squelch-floor).
5. **Slicer.** Once a burst is acquired, it keeps the levels and the early/late sums and samples at the nearest of 4 sampling instants a symbol.
6. **Output.** Symbols (time, bit, power), and the level, noise floor and horizon.

### Why the mid-step read

- The floor alone left half a step of DC in the stream: the mean -27 of 8192, a spur 12 dB over the floor at 0 Hz. That was harmless 1 MHz off the channel, and on it the first try's undoing.
- Rounding in the sink removed the bias too, but gave the ring a zero level. On a channel at DC the noise between packets lies below a step even at gain 40 (the stream's noise is not white: at DC some 6 dB under the bands 1 to 2 MHz off).
- Rounding left it all zeros: the modes' floor (the 2nd percentile of the symbols' power) read pwr 7 and the squelch never closed.
- Read at the middle of its step no sample is zero: the floor reads pwr 99 at gains 40 and 60 (the channel at +1 MHz: 97).
- Every 4th sample (`ubt rx sum off`) is gone, as it would fold the LO's leakage onto a channel at DC; `ubt rx ring` keeps the unit and LO overrides.

## Loss against the genie

The results in this section were taken with the channel at +1 MHz (the LO 5 MHz below it), before it moved to DC. The date is in the [dates table](ubertooth-internals-bugs.md#study-dates-and-setups).

### Boxcar against every 4th sample

When the ring's boxcar replaced taking every 4th sample, the simulator agreed with the board. Its front end got `SUM`, `LOOFF` and the app's 8 bit ring, `RING8`:

| Front end | LE, BER 1e-3 (Eb/N0) | BR, BER 1e-2 |
| --- | --- | --- |
| Boxcar (sums of 4) | 14.6 dB | 16.1 dB |
| Every 4th sample | 18.7 dB | 19.7 dB |
| Every 4th sample, the LO 5 MHz below | 18.6 dB | |

The LO's side alone changes nothing, so a mix by +4 MHz with the LO back above the channel would not add anything worth the ring's change.

### Distance to the ideal receiver

- The demodulator then sat some 2 to 2.5 dB from the simulator's ideal receiver (floating point at 16 MS/s, genie timing: 1e-3 at about 12.7 dB), where it was 6 before.
- Its parameters stay where they were: disc, win, dd_k, toff, nseed, seed_skip and el_shift swept, none moves the 1e-3 point by more than the simulation's 0.3 dB.
- The conclusion then was that what is left would take another structure (a filter matched to GFSK, say), and with it the bit for bit reference. The next study, which splits the gap, showed it would not.

### Where the last 2 dB go

The filter row ("4 taps after the derotation") describes the demodulator of that study; since the move to DC its filter is the plain sum of 4.

The simulator's genie (floating point at 16 MS/s before the analog filter, a Gaussian filter, the phase steps summed over each symbol, the exact carrier offset and symbol timing) got a twin on the ring's 4 MS/s stream (`REF4=1`). The twin's filter, discriminator and timing switch to the demodulator's one at a time (`REF4F`, `REF4D`, `REF4T`).

On the same streams, the SNR at a bit error rate of 1e-3 (LE) and 1e-2 (BR), 1.5 million bits a point:

| Receiver | LE | BR |
| --- | --- | --- |
| Genie at 16 MS/s | 12.89 dB | 13.30 dB |
| Genie on the 4 MS/s ring stream | 13.87 | 14.20 |
| ... with the demodulator's filter (4 taps after the derotation) | 14.32 | |
| ... and its discriminator (Im(z conj z[n-2]) over 2 samples) | 13.85 | 14.27 |
| ... and the nearest of 4 sampling instants a symbol | 14.25 | 14.69 |
| The demodulator, behind the modes' squelch | 14.65 | 15.13 |

The rows of that table split the gap between the genie and the demodulator:

- **The front end, 1 dB:** the 4 MS/s stream. The boxcar's nulls are points, so the noise of the bands around 4 MHz still folds in partly; the 8 bit ring is 0.07 dB of it (`RING8=0`). A better decimation filter would have to fit CPU 1's 3 cycles a sample left.
- **The structure, nothing:** the 4 taps and the cross product, which weighs each phase step by the power, do as well as a Gaussian filter and the phase. A demodulator structure matched to GFSK would not gain anything, nor be worth losing the bit for bit reference.
- **The timing, 0.4 dB:** the sampling instant up to an eighth of a symbol off. The genie's exact rows interpolate linearly between the samples; the demodulator would need the fraction from the preamble.
- **The estimation, 0.4 dB in LE and 0.45 in BR:** the sampling phase chosen, the levels from the preamble.

### BR bursts in the simulator

- The simulator's BR bursts had the preamble's last bit equal to the first sync bit, where it alternates into the sync word. That cost the demodulator 1 dB it does not lose on air.
- The first version of this analysis had BR losing 1.6 dB in its estimation, 0.85 of it to when the acquisition starts (`seed_skip`), which with the bursts right makes no difference.
- BR figures in the studies before this one (in time) are about 1 dB pessimistic for the same reason.
- `test_br_noise_behind_squelch` covers BR in noise behind the squelch.

### Always emitting

- Always emitting, the demodulator acquires few bursts at low SNR (0.06 a burst at 12 dB, 0.26 at 13): the only edge there is a 6 dB step.
- Its curve falls off sooner (LE 1e-2 at 13.27 dB against 11.47 behind the squelch); above 14 dB both agree.

## The channel at DC

With the channel at +1 MHz after the mix, decimating by 4 folded the bands 3 and 5 MHz off onto it, where the sums of 4 reach only -10 and -13 dB: their nulls lie at 4 and 8 MHz.

### Decimation filters compared

`tools/gfsk_sim.c` got a switchable decimation (`DECIM`: `box`, `cic2` and `cic3` the sums convolved with themselves, `lpN` an N tap low-pass) and more 8 bit ring modes (`RING8`: 2 rounded, 3 the floor read at the middle of its step). LE at a bit error rate of 1e-3, behind the modes' squelch:

| Decimation | The demodulator | The genie at 4 MS/s |
| --- | --- | --- |
| The sums of 4, the channel at +1 MHz | 14.62 dB | 13.89 dB |
| Sums of second and third order | 14.86, 15.89 | 13.30, 13.40 |
| A 24 tap low-pass | 13.75 | 13.13 |
| The sums of 4, the channel at DC | 13.61 | 13.00 |

- The higher order sums lose for the demodulator: their passband falls 2 to 3 dB across a channel at +1 MHz, the tones come out unequal, and its discriminator weighs each phase step by the power.
- A flat low-pass gains about as much, for 2 to 3 of CPU 1's cycles a sample.
- With the LO 4 MHz below the channel the aliases fall onto the sums' nulls for nothing.

### The move

- The channel sits at DC now (`UBT_RX_LO_OFFSET_MHZ`), and the demodulator's filter is the plain sum of 4, in the reference, its C and the vector kernels alike.
- The discriminator's sign is as before; the levels and the carrier offset estimate stay.
- The unit tests' generator puts its bursts at DC.

In the simulator, behind the squelch:

| | Channel at +1 MHz | Channel at DC |
| --- | --- | --- |
| LE, BER 1e-3 | 14.62 dB | 13.61 dB |
| LE at the board's -31 dBFS | 15.00 dB | 14.01 dB |
| BR, BER 1e-2 | 15.11 dB | 14.33 dB |
| LE, BER 1e-3, carrier offset +100 kHz | not reached by 17 dB | 16.7 dB |

With a carrier offset of -100 kHz the channel at DC reaches that point 0.3 dB later.

### Strong signals

At a quarter of the ADC's rate the products of its clipping land on the channel itself, and the channel at DC takes them worse than +1 MHz did: the mechanism and the simulated losses are in [ADC clipping products](../radio/impairments.md#adc-clipping-products), the gain control that avoids them in [Clip guard](../radio/gain.md#clip-guard).

## Burst edge in an open squelch

The CONNECT_INDs still missed (about 9 %) matched sniffing's, and the C6's advertisements, 25 dB weaker, were missed as often (10 to 13 %).

### The simulator's additions

To look for the demodulator's share, `tools/gfsk_sim.c` got:

- pairs of bursts (`PAIR`: every second burst 150 us after the one before, `PAIRDB` stronger, with a carrier offset of its own within `PAIRCFO`);
- the squelch as the modes set it (`SQAUTO`: the floor tracked while always emitting over `LEAD` us of noise, plus the margin);
- packets counted as the finder takes them: the access address exactly in the emitted bits, then every payload bit. The time stamp comparison counts a sampling instant half a symbol late as errors, which the finder never sees.

### Lumpy noise and the fix

- At the board's levels at gain 40 (the C6's advertisements at about -31 dBFS from their RSSI, the noise about 20 dB under them, near the 8 bit ring's step) the squelch opens on noise now and then: the ring's steps make the noise lumpy.
- A burst that began while it was open was lost when two groups of noise above the gate came right before it.
- The gate's run had then passed its second group, the only one where the step up was looked at, and the burst was sliced with the phase and levels left by the noise.
- Now a group more than 4 times (6 dB) over the smoothed power before it starts the gate's run over, so the next group decides on an edge as after a pause (`restep` in the reference, in `groups_c()` and `gfsk_groups.S`; `test_step_up_in_open_squelch`).

The simulator over six seeds, LE at -31 dBFS behind the modes' squelch:

| | Before | Step up |
| --- | --- | --- |
| Single bursts, AA not found, 21 / 24 dB | 1.16 / 1.31 % | 0 / 0 |
| An advertisement and a CONNECT_IND 25 dB stronger, 21 dB: first, second lost | 6.67 %, 1.67 % | 0.05 %, 0 |
| The same at 24 dB | 6.82 %, 1.62 % | 0, 0 |
| Acquisitions a burst | 1.1 to 1.35 | 1.2 to 1.5 |

- Nothing changes at 18 dB, where bit errors dominate, or above the ring's steps (-24 dBFS), or in the curves always emitting (LE 1e-3 at 14.65 dB, BR at 20.58).
- The bench times it on the same capture within a cycle (always 51 both, behind the squelch 10 to 11 both).
- The on-air runs are in the [log](ubertooth-internals-bugs.md#burst-edge-on-air).

## Fitting the cycle budget

The demodulator is to fit its budget at 4 MS/s, 60 cycles a sample, without changing a single decision.

### Bit-exact reference

- `src/gfsk_ref.c` is the demodulator of the following measurements, frozen (`CONFIG_APP_UBERTOOTH_GFSK_REF`, default on; in flash, its state in PSRAM).
- `gfsk_demod.c` has to emit the same symbols (time, bit, power) and keep the same level, noise floor and horizon for the same input pushed in the same pieces.
- `ubt rx bench <mhz>` runs both on 4 ms of the stream, always emitting and behind a squelch (floor + 14), in pushes of 256 samples and of random sizes, and reports the first difference.
- `tests/unit/ubertooth_demod` does the same on synthetic streams ([Testing](../dev/testing.md)).
- Changes to the algorithm come later, one at a time, priced with `tools/gfsk_sim.c`.

### The reader

The ring keeps 8 bits a sample, and the session's reader widened every chunk to int16 for the demodulator, some 22 cycles a sample that no log counted.

- `ubt_radio_rx_read8()` copies the 8 bit planes as they are, with 48 samples of history in front for the demodulator's filter, which reads them directly.
- The copy is a word loop, not the S3's ROM `memcpy` ([Chip notes](../dev/chips.md)).

| | Before | After |
| --- | --- | --- |
| Reader, bench | 22 cycles a sample | 5 |
| Reader, in the modes | 30 | 9 |
| Full path, bench | 75 to 77 | 75 to 77 |
| Samples lost sniffing on channels 37 / 38 (15 s runs, the images alternating, two rounds) | 45 / 49 % | 38 / 42 % |
| Packets with a good CRC, same runs | | 40 % more |

### Rewrites in C

- What did not help: the per group logic and the slicer rewritten in C (their state in locals, two or three passes over a batch, a slicer working in segments). All bit-exact, none faster.
- The code runs at about one instruction a cycle (some 95 instructions a group in the per group loop): the cost is the number of instructions, not stalls or spills.
- The next step inside the demodulator was the vector unit for its front end, or assembly.
- The bigger cost was outside the demodulator, in USB polls and the instruction cache: [ubertooth internals: design](ubertooth-internals-design.md).

### The vector unit

The channel then sat at +1 MHz, and the front end's FIR was the derotating filter described here; since the move to DC the vector kernels compute the plain sum of 4 ([The move](#the-move)).

- **Reader.** The reader's copy runs on the unit: two 128-bit loads and stores a step, interrupts locked for its 0.2 us, as for the spectrum analyzer's FFT. 1 cycle a sample, from 5 on the bench and 6 in the modes.
- **Cycle counter.** The session's statistics read the CPU's own cycle counter (the mode thread is pinned to CPU 0) instead of `k_cycle_get_64()`, which reads the system timer under a spinlock, some 1.7 % of CPU 0.
- **Planes.** The demodulator's front end works on planes computed ahead of the paths (`src/gfsk_pie.S`; the same in C in `gfsk_demod.c` for the host tests and for an input not laid out as the unit needs).
- **FIR plane.** The FIR's output z for a stretch of the push, in two passes: u = x - x[n-2] per plane, then z_i = u_i - u_q[n-1] and z_q = u_q + u_i[n-1].
- **Discriminator plane.** While the full path runs, the discriminator x 256, its 32-bit products joined from the low and high halves of `EE.VMUL.S16`.
- **What stays scalar.** The sample loop keeps the running sum and the group power; the closed path reads z instead of the FIR of every fourth sample. The running sum stays scalar: the unit's adds saturate, the sum wraps.
- **History.** The input history grew to 80 samples (the plane's block holding the loop transmit's first sample, and the block before it the unit reads).
- **Check.** `ubt rx bench` checks the planes against C on 8 random and extreme blocks (0 samples differ) and still finds every symbol of the reference.

### Slicer in assembly

The slicer, once a burst is acquired, went to assembly (`src/gfsk_slice.S`; C keeps the acquisition and the flushes).

- The C kept every value in memory around the symbol stores (char stores alias everything) and spilled, some 100 instructions a symbol.
- The assembly keeps the levels and the early/late sums in registers and reads the ring window off one address; the one symbol in 32 whose window wraps the ring's end masks each index.
- It aligns the cursor to the sampling phase only when the phase changed.
- `ubt rx bench` runs it against the C on 4000 random states (cursor, levels, early/late sums and count, rings that wrap 32 bits, a full output): none differs.
- The slicer went from 26 to 19 cycles a sample, the full path from 67 to 59 on the bench (within the 60 for the first time), in the modes from 62 to 57 to 59 open.

### Group logic in assembly

The per group logic then went to assembly too (`src/gfsk_groups.S`, reading the demodulator's fields in place at offsets `gfsk_demod_off.h` lists and `gfsk_demod.c` checks).

- Both kernels were tuned: zero-overhead loops, the configuration in a register of flags, the slicer's state in place, the common path falling through.
- `ubt rx bench` runs each against its C on 4000 random states: none differs.

| | Sample loop | Per group logic | Slicer | Full path, bench | In the modes, open |
| --- | --- | --- | --- | --- | --- |
| Before the vector unit | 23 | 21 | 26 | 75 to 77 | 74 |
| Now | 8 | 17 | 16 to 17 | 50 to 52 | 53 to 55 |

### Cycles a sample, step by step

![Chart of the full path's cycles a sample on the bench against the 60 cycle budget: 75 to 77 for the reference in C, 68 to 70 with the FIR on the vector unit, 65 to 67 with the discriminator too, 59 with the slicer in assembly and 50 to 52 with the group logic too.](ubertooth-demod.svg)

*Each step cut the full path's cost, and the slicer's assembly first brought it under the 60 cycle budget.*

The table is the same data as the figure. Each value is measured (M); the setups are in the log: [the first bench](ubertooth-internals-bugs.md#cycle-cost-bench) for the first row, [the fitting runs](ubertooth-internals-bugs.md#fitting-the-budget) for the others.

| Variant | Full path, bench | In the modes, open | In the modes, closed | Grade |
| --- | --- | --- | --- | --- |
| Before the vector unit | 75 to 77 | 74 | 12 | [M](ubertooth-internals-bugs.md#cycle-cost-bench) |
| The FIR on the unit | 68 to 70 | 67 | 10 | [M](ubertooth-internals-bugs.md#fitting-the-budget) |
| The discriminator too | 65 to 67 | 62 | 10 | [M](ubertooth-internals-bugs.md#fitting-the-budget) |
| The slicer in assembly | 59 | 57 to 59 | not stated | [M](ubertooth-internals-bugs.md#fitting-the-budget) |
| The group logic too (now) | 50 to 52 | 53 to 55 | 10 | [M](ubertooth-internals-bugs.md#fitting-the-budget) |

Long runs showed what short ones did not: in long stretches of open squelch the full path, the finder and USB together came to a little over the 60 cycles. The measurements, and the two changes that halved the loss (the slicer's assembly before acquisition among them), are in [ubertooth internals: design](ubertooth-internals-design.md).

## Modulator: reused symbols

The transmit modes (`apps/ubertooth/src/gfsk_mod.c`) compute every DAC sample at 40 MS/s (40 samples a symbol): an accumulator plus a phase step row, a sine table lookup, a store, 6.7 cycles a sample as a static count, so 267 MHz for real time on one core.

At h = 0.5 (BLE advertising, TX_TEST with the LE modulation) a symbol's start phase is a quarter turn for each earlier bit plus whole IF periods, so it is one of 4 values. The words of a symbol then depend only on the 3 bit history and that start phase: 8 x 4 rows of 40 words, **5 KB** (`struct gfsk_rows`). `gfsk_rows_init()` builds them with the computed path's own symbol loop at the start of each transmit mode (`CONFIG_APP_UBERTOOTH_GFSK_REPLAY`, default on); the DAC filler then copies a row per symbol and the next start phase follows from the bit. Other deviations (BR 160 kHz, TX_GENERIC) and the ramps and edges of a burst keep the computed path.

- **Words.** Identical to the computed path for the first 8192 symbols of a burst (a BLE packet is at most 400). The computed path's IF accumulator advances 16 of 2^32 a symbol more than 4 turns (40 x 4 MHz / 40 MS/s is rounded), which after 8192 symbols can move a sample to the next table entry: at most 4 LSB (`test_replay_equals_the_computed_path`, 12000 symbols).
- **Placement.** Rows in the sample ring's 16 KB scratch (internal DRAM, shared with the other transmit state; the ring is stopped while transmitting), so no static RAM is added. The copy loop `gen_replay()` is in IRAM (596 bytes). The 128-bit copies (ten loads and stores a symbol) run only where `lib/ieee802154/ieee154_dsp.h` allows them since commit 7f60090: vector unit enabled, interrupts masked, 16 byte aligned; otherwise word stores.
- **Measure.** `ubt tx bench` on the board.

| Path | Cycles a sample | Real time at 40 MS/s needs | Grade |
|---|---|---|---|
| Computed (static count) | 6.7 | 267 MHz | D |
| Computed, measured (XIAO S3, best of 32 blocks) | 7.9 | 316 MHz | M |
| Loop transmit, scalar copy | 3.1 | 124 MHz | M |
| Loop transmit, 128-bit copy (interrupts off) | 1.5 | 60 MHz | M |

The over-the-air check of the two paths is in the [log](ubertooth-internals-bugs.md#modulator-on-air).

<!-- nav-start -->
Previous: [ubertooth internals: design](ubertooth-internals-design.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [ubertooth internals: demodulator bugs and bench logs](ubertooth-internals-bugs.md)
<!-- nav-end -->
