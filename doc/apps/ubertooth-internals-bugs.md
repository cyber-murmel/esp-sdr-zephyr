# ubertooth internals: demodulator bugs and bench logs

<!-- nav-start -->
Previous: [ubertooth internals: demodulator studies](ubertooth-internals-demod.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [ubertooth internals: first measurements and other bugs](ubertooth-internals-results.md)
<!-- nav-end -->

The dated bench runs and the demodulator bugs behind [GFSK and Bluetooth LE](../modem/gfsk.md). The studies themselves (stages, simulator tables, cycle budget) are in [demodulator studies](ubertooth-internals-demod.md); the other bugs and the first measurements of the app are in [first measurements and other bugs](ubertooth-internals-results.md). Every value is {term}`measured` (M) unless it says otherwise.

## Study dates and setups

| Study | Date | Setup |
| --- | --- | --- |
| [Squelch floor](#squelch-floor) | 2026-11-11, afternoon | the modes on the XIAO ESP32-S3 |
| [Cycle cost](#cycle-cost-bench) | 2026-11-11 | `ubt rx bench` on the XIAO ESP32-S3 with panel (A4CB8FD1D880) |
| [Fitting the budget](#fitting-the-budget) | from 2026-11-11, evening | the vector unit that night, with the channel at +1 MHz |
| [Burst edge](#burst-edge-on-air) | 2026-11-12, morning | simulator, then the board |
| Loss against the genie | 2026-11-12 | simulator, channel at +1 MHz; the last 2 dB split in the afternoon |
| [Channel at DC](#channel-at-dc-on-air) | 2026-11-12, night | the C6 far from the S3, the host's adapter beside |
| [Squelch gate after a retune](#squelch-gate-after-a-retune) | 2026-11-12, night | the C6 at -15 dBm on channel 39, gain 40 |
| [Modulator on air](#modulator-on-air) | 2026-11-24 | XIAO, the host's Bluetooth adapter |

## Demodulator bugs

The demodulator's own bugs, all fixed, each with a unit test. The squelch floor and the squelch gate after a retune have their own sections above; the bugs of the rest of the app are in [first measurements and other bugs](ubertooth-internals-results.md#bugs-found).

### Look-ahead after a gap

- Problem: the demodulator sliced the look-ahead after a gap, up to the far side of the gap, out of
  stale ring entries.
- Symptom: some 250 made-up symbols a gap.
- Fix: fixed, with a unit test.

### The noise floor tracker

- Problem: the first group after every gap seeded the tracker again. It could also wrap at full
  scale.
- Symptom: a Wi-Fi burst set the squelch up to 30 dB high; once, nothing passed.
- Fix: fixed, with a unit test.

## Squelch floor

The modes set their squelch from a noise floor. How the level and the noise floor follow the gain is in [Gain](../radio/gain.md).

- That floor was the demodulator's tracker after 30 ms of the stream, which follows the mean.
- A measurement that fell into a run of Wi-Fi bursts read up to 25 dB high and kept the mode nearly deaf (6 advertisers instead of 44).
- It is now the 2nd percentile of the symbols' power over the measurement, offset to the tracker's reading of plain noise (`ubt_floor_hist`, unit tests with bursts 91 % of the time).

## Cycle cost, bench

The budget at 4 MS/s is 60 cycles a sample.

- **Full path** (squelch open): 75 cycles a sample with the ring stopped, 77 with it running (no memory contention): 23 in the sample loop, 21 in the per group logic, 26 in the slicer (a build with `GFSK_PROF`).
- **In the modes** about 100: other threads and interrupts in between, and the start of each opening.
- **Behind the squelch** the modes average 20 to 35 cycles a sample, but a busy channel keeps the squelch open for long stretches (9 to 16 % of the time on channels 37 and 38 here), longer than the 2 ms ring absorbs.
- **IRAM.** The slicer, the per group logic and the sample loop run from IRAM. Moving the first two there took the full path from 137 to 103 cycles a sample in the modes; 1.4 KB of internal RAM below the ring banks are left.

## Fitting the budget

The steps after the first bench (the vector unit, the slicer and the group logic in assembly) were measured from 2026-11-11, evening on, with the vector unit that night and the channel at +1 MHz. The values are in the table of [Cycles a sample, step by step](ubertooth-internals-demod.md#cycles-a-sample-step-by-step).

After the group logic's assembly, in a quieter room (16 to 29 % of the samples open on channels 37 and 38, 45 to 105 advertisers) no sample was lost; in the office before, with the copy and the FIR on the unit, 5 to 10 %.

## Squelch gate after a retune

2026-11-12, night. Fixed; the demodulator's reset runs at every tune and every restart of the ring.

### Symptom

- Following caught fewer CONNECT_INDs than sniffing the same connections: 143 of 224 (64 %) over the night against 37 of 40.
- The C6's advertisements right before a missed one were decoded, and the finder never saw the host's CONNECT_IND, not even with a bad CRC.
- Following with le_conn left out (the same code, nothing followed) caught 14 of 16.
- The first connection of every run was caught, and on the advertising channel nothing reset the finder or changed its configuration.

### The reset

The reset zeroed the gate for the burst edge (`s_gate`) along with the stream's state, though `gfsk_demod_set_squelch()` sets it. BR sets its squelch after every hop; the BLE modes set it once, after their first tune.

So from a follow's first retune on (and in promiscuous mode, or after a restart of the ring) every group passed the gate:

- each burst's edge fell on the first group of the 40-sample loop transmit, and its sampling phase and slicing levels were taken from the noise before it;
- a second burst while the squelch stayed open was not acquired anew.

Sniffing kept its first tune and was not affected.

### Fix and result

Now the reset restores the gate from the threshold, in the frozen reference too, which had the same reset. The bench compare and the differential tests stay identical, and `test_reset_keeps_squelch` checks that a stream after a reset decodes as it does with the squelch set right after one.

Interleaved, four pairs of 8 connections (gain 40, the C6 at -15 dBm on channel 39):

| | Gate zeroed (before) | Gate kept |
| --- | --- | --- |
| CONNECT_INDs caught | 25 of 32 | 29 of 32 |
| Connection events followed, missed | 1334, 9.7 % | 1531, 0.9 % |
| Followed connections whose end was missed (`timeout`) | 9 of 25 | 0 of 29 |

- Two more runs with the clean image caught 15 of 16.
- The events they missed (4 %) came almost all from three connections whose end the follower missed (the LL_TERMINATE_IND or the PHY update): it then follows the connection to its supervision timeout.

## Burst edge on air

The simulator's results are in [Burst edge in an open squelch](ubertooth-internals-demod.md#burst-edge-in-an-open-squelch).

- On air, sniffing interleaved (four pairs of 8 connections): CONNECT_INDs 29 and 28 of 32, the C6's advertisements missed 10.0 and 10.2 %, good packets 12517 against 11996. The gain the simulator predicts there (1 to 2 %) is below what 32 connections resolve.
- Following with it caught 15 of 16 and missed 0.6 % of the events, every end of a connection caught.

## Channel at DC on air

The C6 far from the S3 (the host's adapter heard it at -84 to -89 dBm), its good advertisements on channel 39 in 10 s at the modes' gain of 60. The simulator's side is in [The channel at DC](ubertooth-internals-demod.md#the-channel-at-dc).

- **Whole images.** Alternating whole images every three minutes, the far link's fading over minutes (rounds of 6 to 18 and of 90 to 100) left it open: the channel at DC was ahead in 7 of 10 rounds with the sink rounding, behind in 2 of 3 read at mid-step.
- **One image, switched.** One test image had both, switched between runs (`ubt rx dc on|off`, the +1 MHz FIR in C; not kept), alternating every 10 s, the order flipped every pair:

| 20 samples of 10 s runs | The channel at DC | At +1 MHz |
| --- | --- | --- |
| Good advertisements | 1829 | 1303 |
| Runs ahead | 19 of 20 | 1 |

- 40 % more, 26 a run (t = 5.9): the simulator's 1 dB at a knee this steep.
- **Close to the S3**, the edge reached by lowering the gain instead, it did not show. At gains 27 and 30 the two tied (105 against 104, 131 against 128, the sink rounding); at 24 the channel at DC lost (9 against 22, one round).
- There the receiver's noise lies below a step of the 8 bit ring (rounded, the floor falls 6.5 dB at gain 24): a signal a step or two above zero, which at DC turns slowly through its steps. The simulator, whose noise always spans a step, models that regime poorly.
- The modes run at 40 to 60.

### Following

The C6 far, alternating the images, two rounds of five connections at each gain, the order flipped in the second:

| Ten connections each | +1 MHz, gain 40 | DC, gain 40 | +1 MHz, gain 60 | DC, gain 60 |
| --- | --- | --- | --- | --- |
| CONNECT_INDs followed | 10 | 9 | 8 | 7 |
| Events missed | 29 % | 33 % | 19 % | 14 % |
| The host's packets on channel 39 with a bad CRC | 0 of 200 | 3 of 223 | 5 of 207 | 7 of 161 |
| The C6's advertisements decoded | 0 | 59 | 640 | 904 |
| Stream lost | 0.004 % | 0.052 % | 0.005 % | 0.014 % |

- With the C6 far both miss a fifth to a third of the events (close by, 1 %).
- At gain 40 the channel at DC heard the C6's advertisements, +1 MHz none.
- The host's packets fail somewhat more often at DC, too few to tell apart (another run at gain 60 lost 5 of 39).

## Modulator on air

2026-11-24. The XIAO's BTLE_SLAVE advertising (an ADV_IND every 100 ms on 2402 MHz) is seen by a host's Bluetooth adapter (`bluetoothctl scan on`) with the loop transmit path and with the computed path (`CONFIG_APP_UBERTOOTH_GFSK_REPLAY=n`). One 20 s loop transmit scan missed it and a 30 s one found it, so treat that as reception, not as a delivery rate. The paths are described in [Modulator: reused symbols](ubertooth-internals-demod.md#modulator-reused-symbols).

<!-- nav-start -->
Previous: [ubertooth internals: demodulator studies](ubertooth-internals-demod.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [ubertooth internals: first measurements and other bugs](ubertooth-internals-results.md)
<!-- nav-end -->
