# Paced streams

<!-- nav-start -->
Previous: [Transmit](transmit.md) · Up: [Samples in and out](index.md) · Next: [Sample rates per board](rates.md)
<!-- nav-end -->

Where no engine path fits, or the rate is low, the CPU paces register reads and writes at the sample instants. This page gives the rates, the ceilings and the pitfalls of that path on the ESP32-C6, ESP32-C5 and ESP32-S31.

## How pacing works

Receive reads the modem's IQ estimator, transmit writes the TX DC value register. Both are introduced in [The sample chain](chain.md#hardware-that-moves-samples). The chain-on steps for transmit are in [Transmit](transmit.md#turning-the-chain-on).

- The library calls are `esp_sdr_rx_paced_*()` and `esp_sdr_tx_paced_*()` in `esp_sdr_paced.h`.
- They run on the ESP32-C6 and ESP32-C5 in both directions, and on the ESP32-S31 for transmit.
- The CPU paces both directions with interrupts locked and serves USB between samples, never so late that a sample instant moves.
- Pacing on absolute targets turns stalls into jitter, not lost samples.
- On the C5 both transmit loops see stalls of 3 to 36 us now and then, even with interrupts locked (M). The cause is unknown.

### Keep the timed loop in IRAM

- **Problem:** a timed loop, or its input callback, runs from flash.
- **Symptom:** late writes now and then, up to 2255 cycles, 7 us, with interrupts locked (M, S31).
- **Fix:** run the poll and the input callback from IRAM. With only the poll in IRAM the late writes stayed.
- **Check:** the same loop in IRAM shows none in 40 s (M). The integration test's IRAM stream keeps every rate with a worst lateness of 27 cycles (M).

The block path's `tx dc` loop and its input callback now run from IRAM; that is not yet measured. The C5's unexplained stalls came from flash code as well. That they have the same cause is untested. The setup and the figures per run are in [Rate measurements](../dev/rate-measurements.md#paced-streams-setups-and-history).

## Receive: IQ estimator sums

The CPU reads the estimator's running sums at the sample rate and sends their differences. Each sample is the sum of 80 MHz / rate inputs, a boxcar decimator. The rates a host can ask for are in [osmosdr serial](../../apps/osmosdr/doc/serial.rst).

### Boxcar decimation and rates

- At 2 MS/s the C6's CPU reads the sums every 80 cycles. Each difference is a boxcar of 40 inputs, one 802.15.4 chip.
- What each link carries is in [Host transports](transports.md).

### Block fill at 2 MS/s

- Above 250 kS/s the items are 8 bit, filled a block at a time by a tight loop. It takes 59 CPU cycles a sample of the 80 there are at 2 MS/s (M).
- The digital gain is a power of 2 there.
- The link's turn between blocks makes the next poll a few samples late. The fill gives each sample that poll missed an equal share of its sums, so the samples stay on their grid.
- 2.5 MS/s leaves 3 % of the samples late (M); 3.2 MS/s does not fit.

:::{dropdown} The fill call
The tight loop is `esp_sdr_rx_paced_fill_iq8()`.
:::

### Late polls

- **Problem:** between block fills, osmosdr serial turns to its link, which outlasts the loop's slack of some 20 cycles.
- **Symptom:** the next poll comes late, so one sample spans several windows: a spike of about three times the level. The loop then catches up with polls back to back, each over a window of 0.75, which skews some 32 samples (16 us at 2 MS/s).
- **Fix:** the link's turn comes once a block (1.02 ms), and a poll whole periods late gives each sample it missed an equal share of its sums.
- **Check:** 97 and 98 % of the S3's frames decode (M). Three times the 802.15.4 frames of a Zigbee network in range arrive, and five to seven times the Bluetooth LE packets (M).

The glitch this removed, with the capture that found it, is in [Rate measurements](../dev/rate-measurements.md#paced-streams-setups-and-history).

## Transmit: TX DC register

- The host's samples go to the TX DC value register ([The sample chain](chain.md#tx-dc-value-register)).
- On the C6 and C5 they pass an 8-tap-per-phase FIR; 250 kS/s goes to the DAC as it is.
- The C6 and C5 tune whole MHz on this path.

### DAC rates per chip

| Chip | DAC rate | Tuning range | Power steps |
|---|---|---|---|
| ESP32-C6 | up to 250 kS/s (125 kS/s x 2) (S) | 2400 to 2500 MHz | 0 to 15, 2 dB each (S); [not measured](../radio/gain.md#level-per-chip) |
| ESP32-C5 | 500 kS/s (125 kS/s x 4) (S) | 2150 to 2716 and 4734 to 5900 MHz | 0 to 15, 2 dB each (S, {term}`disputed`: [the step did nothing](../radio/gain.md#level-per-chip) in one bench) |
| ESP32-S31 | up to 1 MHz per word, 2 MHz with the block path (S) | the S31's range | the samples carry the level |

- The power steps of the C6 and C5 are in [osmosdr serial](../../apps/osmosdr/doc/serial.rst).
- Below 2400 MHz the C5 tunes [through the PLL offset](../radio/tuning.md#esp32-c5). The S31's range is in [Tuning](../radio/tuning.md).
- On the C5-Zero bench the vendor tone's power step changed nothing on either C5 path ([Gain](../radio/gain.md#level-per-chip)).
- On the S31 the rate times the interpolation factor must divide 320 MHz. The factor is 8, 4, 2 or 1, the largest that fits.

### Store cost and rate ceilings

| Quantity | ESP32-C5 | ESP32-S31 |
|---|---|---|
| A store to the TX DC register | 15 CPU cycles (M) | 48 CPU cycles at 320 MHz (M) |
| A load from it | 18 cycles (M) | 48 cycles (M) |
| The library's poll keeps | up to 1.35 MS/s (S) | 250 kS/s x4 and 125 kS/s x8 (M) |
| A loop that only stores prepacked words | exactly up to 8 MS/s (S) | 2 MS/s exactly (M) |

- The C5 poll costs about 177 cycles per sample (M): its loads come from `.bss` and its code from flash. The tight loop's ceiling is about 8.8 MS/s (D).
- On the S31 the per-word path costs about 220 cycles a write at x8, at -O2 from IRAM (M). It keeps 250 kS/s x4, a write every 320 cycles, and 125 kS/s x8 at most.
- On the S31 250 kS/s x8 falls behind at 181k inputs a second (M). The tight loop reaches 5 MS/s with a few late writes (M). At 8 MS/s a store no longer fits its 40 cycles (D).
- For comparison, on the S31 TCM costs 6 and 5 cycles and the cycle counter 8 (M).

### Block path on the S31 with SMP

With SMP and `CONFIG_ESP_SDR_PACED_TX_BLOCK=y`, the poll only stores a DAC word and takes the next from a block of 128 words. A thread on the other core computes the words into a ring of 4 blocks.

- The poll, the pop and the swap cost about 46 + 7 cycles beyond the store. The fill runs on the other core.
- On one core a write every 160 cycles (2 MHz) does not hold the fill and the poll. At 1 MHz or less the single-core block path was no better than the per-word one.
- The block path is a separate build: the per-word path is the build with the option off, not a silent degradation.
- The reasoning is in [Hot loops](../dev/hot-loops.md), item 6.

:::{dropdown} Block path rules
- **Cores.** The start call creates the fill thread on the core the caller is not on (a MicroPython snapshot runs on the interpreter thread, CPU 0, so its fill is on CPU 1). It spins there until the stop call, which waits for it.
- A start after a stop is clean. A start while one runs gives `-EBUSY`.
- The fill thread outranks every thread on its core. Those are frozen for the stream's length, so the caller must not need a mutex or a service of such a thread.
- Start and stop sleep: do not call them with interrupts or the scheduler locked.
- **The caller stays on its core** from the start to the stop. Pin it; `CONFIG_SCHED_CPU_MASK_PIN_ONLY` does. A caller moved onto the fill core would not run again before the stop, and the sync call returns `-EPERM` if it finds itself there.
- **Sync can fail.** It returns `-ETIMEDOUT` when the blocks do not come within 1 s, for example from an input callback that blocks or a held fill core.
- Stop the stream then. Until a successful second sync the poll resends the idle word and counts `starved`, and the sample count stays 0.
- A loop that waits on the count needs its own bound.
- **No fall back.** With no second core, a refused pin or a core that does not run the thread within 200 ms, start returns `-ENODEV` and touches no hardware.
- **Sync is required.** The thread takes the first two blocks of inputs in the sync call, while the caller waits. The caller busy-waits meanwhile, and interrupts may be locked.
- The thread then fills the free blocks ahead. The input callback runs on that thread, up to the ring's block count ahead of the DAC (at x8, 64 inputs for four). The sample and event counts are what has played.
- **Locks.** Lock interrupts around the poll loop with `arch_irq_lock()`. Under SMP `irq_lock()` takes the global lock, which a kernel call on the other core would wait for.
- The input callback must take neither lock and must not block. Its data is shared by two cores: set it up before the start or the sync, and read its results after the stop.
- **Between the cores.** A block's state (free, ready, playing) is the only shared word, written with release and read with acquire. Words, miss maps and history belong to one side at a time.
- Internal RAM has no cache between the cores. A block not ready at the swap is played again and counted as starved.
- Four blocks absorb a stall of the fill core of up to three blocks of playing time.
- **Memory.** In internal RAM the ring and the history take 2.9 KB, the thread's stack 1.7 KB and its thread object 0.3 KB. In IRAM the poll takes 148 B and the fill code about 2 KB.
:::

:::{dropdown} Block path symbols, tests and measuring
- The thread is in `esp_sdr_paced_blk.c`: the input callback and the FIR. The ring size is `CONFIG_ESP_SDR_PACED_BLOCKS`, the block size `CONFIG_ESP_SDR_PACED_BLOCK_WORDS`.
- The fill costs 78 to 91 cycles a word at 128 units a step, up to 162 to 208 at one unit, on top of a store of 52 and a poll of 46 cycles.
- Single-core worst lateness was 76 to 111 cycles against 27 for the per-word path.
- The stack is `CONFIG_ESP_SDR_PACED_FILL_STACK_SIZE` at 1024 plus the kernel's guard. The stop call logs the stack left with `INIT_STACKS`.
- Tests: `tests/unit/paced_blk` runs on native_sim with rings of 2 and 4 blocks, bit exact against the per-word path.
- `tests/integration/esp_sdr_tx_paced_api` scenario `.s31.smp` asserts 250 kS/s x8, 500 kS/s x4, 400 kS/s x4 and 125 kS/s x8 in `test_block_rates`. A ladder up to 3.2 MHz of writes is printed only.
- Measure with rfprobe built with SMP and the option: `tx dc 250000 31250 2000 8000 8` and `tx dc 500000 62500 2000 8000 4` print late, late_max and starved.
:::

### S31 measurements

These are results on the ESP32-S31 (M). The setup is in [Rate measurements](../dev/rate-measurements.md#paced-streams-setups-and-history).

#### Clock and sign

- The level follows the samples only ([Gain](../radio/gain.md#level-per-chip)).
- A 100 kHz tone at 2 MS/s lands 100.08 kHz above the S31's own LO line in the same capture, on the + side. A 300 MHz clock would put it at 93.75 kHz.
- So the clock and the sign check out: I/Q need no swap.

#### Interpolation images

The images the interpolation leaves, for a 31.25 kHz tone at 8000 of 32767:

| Product | Level (dBc) | Grade | Note |
|---|---|---|---|
| Input-rate images | -17 at x1; -53 to -57 from x4 | M | |
| DAC-rate hold images | -30 | M | as a zero-order hold predicts |

The DAC-rate hold images are at 1 MHz, at 250 kS/s x4 and 125 kS/s x8. The I/Q image, the LO leakage and the third order of the same tone are in [Impairments](../radio/impairments.md#transmit-per-chip). Where the transmitter compresses is in [Gain](../radio/gain.md#transmitter-compression).

#### Buffered snapshots

MicroPython's `esdr.tx_start(buf=...)` plays a buffer once through this path, as the C5 does. Its limits (buffer size, interrupt lock, statistics, cost per call) are in [micropython](../../apps/micropython/README.rst).

#### No hardware pacing

Pacing the TX DC store from the CPU is the only way found: ETM has no task that writes a register value.

#### Panel coexistence

- The panel takes interrupts locked for a snapshot's length. 50 snapshots of 50 ms beside the waterfall app left no underrun (M).
- The stream it shows went on after each snapshot.
- Its frame counter, an interrupt, misses the VSYNCs meanwhile: about 1.9 of the 2.9 a snapshot spans.
- The DMA keeps scanning out the picture.

## Registers per chip

The C6's registers are on [ESP32-C6 registers](../dev/registers-esp32c6.md). The C5's IQ estimator is the C6's. The S31 has no IQ estimator and transmits only. The TX DC value register of the C5 and the S31 is in [Transmit registers](../dev/transmit-registers.md#paced-transmit-registers).

## Further reading

- **Use it:** [Host transports](transports.md): what each link carries.
- **Go deeper:** [Hot loops](../dev/hot-loops.md): why the timed loop is built this way.
- **Evidence:** [Rate measurements](../dev/rate-measurements.md): setups and history of the paced runs.
- **Look up:** [Transmit registers](../dev/transmit-registers.md): the TX DC value registers.

<!-- nav-start -->
Previous: [Transmit](transmit.md) · Up: [Samples in and out](index.md) · Next: [Sample rates per board](rates.md)
<!-- nav-end -->
