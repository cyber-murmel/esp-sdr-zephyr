### Results

The simulator `tools/gfsk_sim.c` prices the demodulator against an ideal receiver, the genie. The table gives the SNR each needs, behind the modes' squelch. Each value is {term}`measured` (M) in the simulator, written M (simulated); the studies are in the [demodulator studies](../../apps/ubertooth-internals-demod.md#the-move).

| Channel | LE, BER 1e-3 (dB) | BR, BER 1e-2 (dB) | Grade |
| --- | --- | --- | --- |
| At DC | 13.61 | 14.33 | [M (simulated)](../../apps/ubertooth-internals-demod.md#the-move) |
| Genie on the same 4 MS/s stream, at DC | 13.00 | not measured | [M (simulated)](../../apps/ubertooth-internals-demod.md#decimation-filters-compared) |

The demodulator sits 0.6 dB from the genie for LE (D). The gap is its timing and estimation, not its structure (from the +1 MHz study, M (simulated)).

:::{dropdown} Where the last 2 dB went
The split was made with the channel at +1 MHz, at a bit error rate of 1e-3 for LE and 1e-2 for BR (M (simulated), [study](../../apps/ubertooth-internals-demod.md#where-the-last-2-db-go)). The genie at 16 MS/s needed 12.89 dB (LE) and 13.30 dB (BR). What lies between it and the demodulator splits into four parts:

- **The front end, 1 dB:** the 4 MS/s stream.
- **The structure, nothing:** its filter and discriminator do as well as a Gaussian filter and the phase.
- **The timing, 0.4 dB:** the sampling instant up to an eighth of a symbol off.
- **The estimation, 0.4 dB in LE and 0.45 in BR:** the sampling phase and the levels from the preamble.
:::

:::{dropdown} Why the channel sits at DC
At +1 MHz the same simulator needed 14.62 dB for LE and 15.11 dB for BR, against 13.61 and 14.33 at DC (M (simulated), [study](../../apps/ubertooth-internals-demod.md#the-move)). On the air, with the C6 far from the S3 at the modes' gain of 60, the channel at DC decoded 1829 good advertisements against 1303 at +1 MHz, and was ahead in 19 of 20 runs (M, [log](../../apps/ubertooth-internals-bugs.md#channel-at-dc-on-air)). Following connections, both placements missed a fifth to a third of the events. At gain 40 only the channel at DC heard the C6's advertisements (M, same log).
:::

Always emitting, without a squelch, the demodulator acquires few bursts at low SNR: 0.06 a burst at 12 dB and 0.26 at 13 (M (simulated), [study](../../apps/ubertooth-internals-demod.md#always-emitting)). Its curve falls off sooner than behind the squelch, and above 14 dB both agree.
