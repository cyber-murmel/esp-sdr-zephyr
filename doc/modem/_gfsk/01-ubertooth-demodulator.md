## Ubertooth demodulator

[ubertooth](../../../apps/ubertooth/README.rst) runs the device side of an Ubertooth One on the ESP32-S3. A software demodulator replaces the CC2400's GFSK demodulator. Only the ESP32-S3 runs it, because it reads that chip's 4 MS/s ring stream. The stages, the studies behind them and the cycle budget are in the [demodulator studies](../../apps/ubertooth-internals-demod.md); the rest of the app is in [ubertooth internals](../../apps/ubertooth-internals.md).

### How the receiver works

The ring's stream is decimated by 4 with sums ([Decimation by four](../../samples/rings-s3.md#decimation-by-four)). The wanted channel sits at DC in it: the LO is 4 MHz below the channel ([Tuning](../../radio/tuning.md#lo-placement)). Six stages follow:

1. **Mid-step read.** Each 8 bit sample is read at the middle of its step, so no bias sits on the channel.
2. **Filter.** A plain sum of 4 samples. Its nulls fall on every multiple of 1 MHz from the channel: for BR the neighbors at ±1 MHz fall into them, for LE those at ±2 MHz.
3. **Discriminator.** The phase step over 2 samples. The cross product weighs each step by the power.
4. **Squelch and gate.** Groups of samples are checked against a squelch level and a gate for the burst edge.
5. **Slicer.** Once a burst is acquired, it samples at the nearest of 4 sampling instants a symbol.
6. **Output.** Symbols (time, bit, power), and the level, noise floor and horizon.

:::{dropdown} Stage details
- Mid-step read: the sample is x + 1/2. In the sum of 4 that is a constant 2; the frozen reference gets (x << 6) + 32.
- The sum of 4 is the same in the reference, in its C and in the vector kernels.
- Discriminator: Im(z conj z[n-2]) over 2 samples.
- The sample loop keeps the running sum and the group power. The per group logic holds the squelch and the gate (`s_gate`, set by `gfsk_demod_set_squelch()`).
- The slicer keeps the levels and the early/late sums.
:::

### Use it

Start a mode on the ESP32-S3 with `ubt rx start <mhz> [gain]` (the modes run at gains 40 to 60) and read its counters with `ubt rx stats`. `ubt rx bench <mhz>` runs the demodulator against its frozen reference. The commands are in [ubertooth](../../../apps/ubertooth/README.rst).

### Cost against the cycle budget

The budget at 4 MS/s is 60 cycles a sample. Each value is measured (M). The log also holds the cycles before the work, about 100 in the modes, and the average behind the squelch, 20 to 35. See [cycle cost](../../apps/ubertooth-internals-bugs.md#cycle-cost-bench).

| Case | Cycles a sample | Grade |
| --- | --- | --- |
| Full path on the bench | 50 to 52 | [M](../../apps/ubertooth-internals-demod.md#cycles-a-sample-step-by-step) |
| In the modes, squelch open | 53 to 55 | [M](../../apps/ubertooth-internals-demod.md#cycles-a-sample-step-by-step) |
| In the modes, squelch closed | 10 | [M](../../apps/ubertooth-internals-demod.md#cycles-a-sample-step-by-step) |

The full path fits CPU 0's budget. The kernels of the group logic and the slicer are assembly. Restructured C versions were bit-exact but no faster. The demodulator emits the same symbols as a frozen reference, which `ubt rx bench` checks. The [step-by-step figure](../../apps/ubertooth-internals-demod.md#cycles-a-sample-step-by-step) shows how the cost fell from 75 to 77 cycles to 50 to 52.

### Limits

- **Timing and estimation.** Not done. With the channel at +1 MHz each cost about 0.4 dB.
- **Strong signals.** At a quarter of the ADC's rate the products of its clipping land on the channel itself, and the channel at DC takes them worse than +1 MHz did. The mechanism is in [ADC clipping products](../../radio/impairments.md#adc-clipping-products), the gain control that avoids them in [Clip guard](../../radio/gain.md#clip-guard).
- **A busy channel.** It keeps the squelch open for long stretches, longer than the 2 ms the ring absorbs: 9 to 16 % of the time on channels 37 and 38 (M, [log](../../apps/ubertooth-internals-bugs.md#cycle-cost-bench)).
- **Noise below the ring's step.** Close to the S3 at gain 24 the receiver's noise lies below a step of the 8 bit ring. There the channel at DC lost to +1 MHz (M, [log](../../apps/ubertooth-internals-bugs.md#channel-at-dc-on-air)). The modes run at gains 40 to 60.

### Pitfall: following missed connections

Symptom: following caught fewer CONNECT_INDs than sniffing the same connections. Fix: the demodulator's reset keeps the burst edge gate. It had zeroed the gate, so after a follow's first retune every group passed it. Check, following at gain 40:

| Following, gain 40 | Value | Grade |
| --- | --- | --- |
| CONNECT_INDs caught | 29 of 32 | [M](../../apps/ubertooth-internals-bugs.md#fix-and-result) |
| Connection events missed | 0.9 % | [M](../../apps/ubertooth-internals-bugs.md#fix-and-result) |
