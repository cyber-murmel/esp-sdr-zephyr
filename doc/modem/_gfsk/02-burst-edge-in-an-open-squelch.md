
### Pitfall: a burst edge in an open squelch

Symptom: the demodulator lost bursts that began while the squelch was already open. At gain 40 the ring's steps make the noise lumpy, so the squelch opens on noise now and then, and the demodulator then slices a burst with the phase and levels left by the noise.

Fix: a group more than 4 times (6 dB) over the smoothed power before it starts the gate's run over. The next group then decides on an edge as after a pause.

Check: the table is from the simulator, LE at -31 dBFS behind the modes' squelch. Each value is {term}`simulated` and graded D (simulated); the [study](../../apps/ubertooth-internals-demod.md#burst-edge-in-an-open-squelch) has the setup and the values before the fix.

| Bursts lost, with the fix | Value | Grade |
| --- | --- | --- |
| Single bursts, access address not found, at 21 / 24 dB | 0 / 0 | [D (simulated)](../../apps/ubertooth-internals-demod.md#lumpy-noise-and-the-fix) |
| An advertisement and a CONNECT_IND 25 dB stronger, at 21 dB: first, second | 0.05 %, 0 | [D (simulated)](../../apps/ubertooth-internals-demod.md#lumpy-noise-and-the-fix) |

Nothing changes at 18 dB, where bit errors dominate, or above the ring's steps (-24 dBFS). On air, 32 connections are too few to resolve the 1 to 2 % the simulator predicts (M, [log](../../apps/ubertooth-internals-bugs.md#burst-edge-on-air)).
