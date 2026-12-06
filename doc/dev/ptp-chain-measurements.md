# PTP chain measurements

<!-- nav-start -->
Previous: [IEEE 802.15.4 bench](ieee802154-measurements.md) · Up: [Reference](index.md) · Next: [Receive bench measurements](rxbench-measurements.md)
<!-- nav-end -->

This log holds the setups, dates and values behind the [PTP chain](../../tests/bench/ptp_chain/README.rst) bench: the offset between the IEEE 1588 clocks of two ESP32-S31 CoreBoards. Read it to see what a figure rests on. The summary comes first, then the entries of the bench of 2026-11-26. Every value is {term}`measured` (M) unless it says otherwise.

## Summary

| Result | Value | Grade | Entry |
|---|---|---|---|
| Frames lost, direct cable | 0 in 3 million exchanges | M | [Chain on a direct cable](#chain-on-a-direct-cable-bench-2026-11-26) |
| Offset noise per exchange | 5.4 to 5.7 ns rms | M | [Chain on a direct cable](#chain-on-a-direct-cable-bench-2026-11-26) |
| Offset noise with the servo on | 0.085 ns rms of 1 s means | M | [Chain on a direct cable](#chain-on-a-direct-cable-bench-2026-11-26) |
| PPS offset between the boards, direct cable | -0.18 ns on average at delays 516, 524, 532 ns; -3.6 or +3.9 ns at 520, 528 ns | M | [PPS on an oscilloscope](#pps-on-an-oscilloscope-bench-2026-11-26) |
| PPS offset between the boards, switch | -3.2 to +3.6 ns, 2.3 ns rms | M | [Over a switch](#over-a-switch-bench-2026-11-26) |
| Servo with 1 round per burst at 2 Hz | oscillated, locked out | M | [Servo soak](#servo-soak-bench-2026-11-26) |
| Flexible PPS mode | absent on the S31 | M | [Flexible PPS mode](#flexible-pps-mode-on-the-s31-bench-2026-11-26) |
| Fixed PPS modes | 1 pulse/s at mode 0; every 8.389 ms at mode 8 | M | [Fixed PPS modes](#fixed-pps-modes-bench-date-not-recorded) |

## Chain on a direct cable, bench 2026-11-26

Setup: two CoreBoards over a direct gigabit cable, chain stats and `chain dump` analyzed on the host. In-loop only, no external reference. A unit test on the host (`tests/unit/ptp_chain`) covers stamp conversion, pairing, signs and the fit.

- No frame lost in 3 million exchanges.
- 5.4 to 5.7 ns rms per exchange. The noise is white: means of 98 exchanges give 0.62 ns.
- Mean one-way delay about 519 ns.
- TDEV 0.6 ns at 1 s at 128 bursts/s.
- With the servo on: 0.085 ns rms of the 1 s offset means. This run used `chain start 10000 50`.
- Free-running crystal pair: ADEV about 4e-9 to 5e-9 at 1 s. The rate drifted by about 120 ppb in 9 minutes after power-up.

## PPS on an oscilloscope, bench 2026-11-26

Setup: a Siglent SDS2504X Plus with 10x probes on both GPIO2 pins, the scope's FRR statistics C1 to C2 at 15 measurements/s. Both boards ran `chain pps 8`, with the servo on at `chain start 1000 2`. Link: a direct cable.

- Per edge, 7.6 ns rms between the boards. With both probes on one pin: 15 ps rms and skew -0.05 ns, which is subtracted below.
- Over 12 link-ups (both boards reset, 40 s of edges each, about 0.3 ns standard error) the mean one-way delay took the levels 516, 520, 524, 528 and 532 ns.
- At 516, 524 and 532 ns the PPS offset was -0.18 ns on average (6 link-ups, -0.48 to +0.42 ns).
- At 520 and 528 ns it was -3.6 or +3.9 ns (6 link-ups).

Reading: each direction's delay is set at link-up in 8 ns steps (one 125 MHz period). The mean delay moves in 4 ns steps, and the offset error is half the difference: 0 or 4 ns depending on the parity, with a sign the two-way exchange cannot see. Renegotiating the link until the delay is on an "even" level leaves about 0.2 ns between the boards' PPS.

The levels belong to this cable and pair of boards. That an even level never carries 8 ns rests on 6 link-ups.

## Over a switch, bench 2026-11-26

Setup: the same method over a cheap unmanaged gigabit switch, with only the scope and the two boards on it, 12 link-ups.

- Mean one-way delay 2824 to 2838 ns, with no levels (3.5 ns rms).
- 36 to 40 ns rms per exchange, and 13 to 17 ns rms per PPS edge.
- The PPS offset was -3.2 to +3.6 ns: 2.3 ns rms over the link-ups (about 0.6 ns standard error each), mean +0.4 ns.
- With four links on the path, each set at its own link-up, the even or odd rule of the direct cable does not carry over (correlation with the delay 0.5).

## Servo soak, bench 2026-11-26

With 1 round per burst the uke's exchange spans a whole burst interval and arrives a burst late. At the 2 Hz default of `chain servo on`, that loop oscillated and locked out. The rule that follows: use at least 2 rounds per burst with the servo.

## Flexible PPS mode on the S31, bench 2026-11-26

With PPSEN0 written first, the PPS control register reads back 0x5. Only the fixed-mode field sticks; PPSEN0 and TRGTMODSEL0 do not. The interval register reads 0. Then `chain pps flex` and `chain pps stop` write the old control value back (a fixed-mode output runs on) and return -19. Use fixed mode. The register layout is in the [internals](../apps/ptp-chain-internals.md#pps-output).

## Fixed PPS modes, bench date not recorded

Measured on the S31 with an oscilloscope, in digital rollover: mode 0 gives one pulse per second, one 13 ns increment wide. Mode n gives a rising edge every 2^(31 - n) ns of PTP time; mode 8 gives 8.389 ms, 119 edges/s. Every edge lands on the first increment past its nominal time, with a different increment phase, so many edges average far better than 1 PPS.

## Not verified

- The offset is exact only for symmetric one-way delays. A cable and PHY asymmetry shows up as a constant bias of half the difference (0 or 4 ns per link-up on the direct cable).
- The stamp resolution is the 13 ns increment grid.

<!-- nav-start -->
Previous: [IEEE 802.15.4 bench](ieee802154-measurements.md) · Up: [Reference](index.md) · Next: [Receive bench measurements](rxbench-measurements.md)
<!-- nav-end -->
