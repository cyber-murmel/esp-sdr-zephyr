# Burst gating and detection

<!-- nav-start -->
Previous: [GFSK and Bluetooth LE](gfsk.md) · Up: [Modulation and coding](index.md) · Next: [QAM and OFDM](qam-ofdm.md)
<!-- nav-end -->

This page explains how a sample stream becomes classified bursts: detected, cut out, decoded when the protocol is known and analyzed when it is not. You learn the stages, where they run and their limits. Read [Channelizer](channelizer.md) and [IEEE 802.15.4](ieee802154.md) first.

## Concept

The detector and decoders are those of [pcap](../../apps/pcap/README.rst). It runs them on the WHY2025 badge's ESP32-P4 for what its ESP32-C6 radio receives, in two modes:

- the **survey**: the C6's gapless stream goes through the P4's [filterbank](channelizer.md#polyphase-filterbank-on-the-esp32-p4) and a burst detector watches each channel;
- the **channel mode**: one channel at 2 MS/s from the C6's paced receive ([Paced streams](../samples/paced.md)). <!-- hex-ok -->

The P4's threads, its burst pool and the follow mode are in [pcap internals](../apps/pcap-internals.md). The same channel detector and decoders also run in MicroPython and on a host ([Where it runs](#where-it-runs)).

This page builds on [IEEE 802.15.4](ieee802154.md) and [GFSK and Bluetooth LE](gfsk.md). It comes before the wideband link of [QAM and OFDM](qam-ofdm.md).

### Width sorting on the C6

The C6 can sort what it keeps by width before it reaches the link. It is opt-in and off by default. A chunk of kept samples that decorrelates fast goes to the link as a short record in place of its samples. That is a band wider than some 10 MHz, such as Wi-Fi. On the P4 the survey assembler joins these records into wideband runs ([Survey assembler](#survey-assembler)).

The C6's gapless receive and its burst gating by the IQ estimator are in [Gapless receive](../samples/rings-c6.md#esp32-c6-gapless-80-mss).

:::{dropdown} The rule, the record and the code
- The sorting is the user's choice for the C6 (`lib/esp_sdr/src/esp_sdr_gapless_sort.h`), flag `ESDR_GAPLESS_F_WIDE`.
- **Rule.** The C6 judges each chunk of kept samples (an estimator interval's length) by how fast it decorrelates: its correlations 4, 6 and 10 samples apart (50 to 125 ns) against its power above the noise, at 50 points.
- All three below a half means a wide band (Wi-Fi).
- A flat 17 MHz band gives 0.17, 0.19, 0.06; a 2 MHz one 0.98, 0.96, 0.90; two equal narrow tones keep one of the three above 0.5 at any spacing.
- **Record.** A wide chunk goes to the link as a 4-sample record (`ESDR_SEG_WIDE`, `struct esdr_seg_wide`): its span, the lag-one correlation whose angle is the signal's mean frequency, and the three correlations.
- The threshold servo counts the bytes saved. `ESDR_REQ_GET_GAPLESS_STATS` counts the chunks judged, those sent as records and the cycles by activity.
- Its arithmetic is 32-bit throughout: 64-bit divisions went to libgcc in ROM and made the ring's switch late.
- Sorting is off at 40 MS/s (`ESDR_GAPLESS_F_HALF`).
:::

### Survey assembler

Each channel of the P4's filterbank has a detector. The survey assembler turns the detectors' openings into bursts. The bank's channels and rates per mode are in [pcap](../../apps/pcap/README.rst).

- **Bursts.** Each channel's opening becomes a burst: the detector's frames, with a short gap zero filled so that every sample keeps its time.
- **Holes.** A hole of two windows or more in the C6's stream ends every open burst there. A channel held open over it would otherwise fill its burst with zeros.
- **Wideband bursts.** A signal that opens six or more adjacent channels at once is kept as one wideband burst without samples: its span, duration and power. The C6's width records join into wideband runs.
- **Discards.** Bursts that never got loud after a hole go back unseen.

:::{dropdown} Survey assembler symbols
- The bank is `esdr_pfbq`, a detector `esdr_detq`, the assembler `src/survey.c`.
- A burst is the struct of `burst.h`, filled with `esdr_detq_take()`. A hole sets `BURST_F_HOLE`.
:::

### Channel detector

The channel mode's detector watches one channel's power in blocks of 16 samples.

- **Rule.** The power of each block is compared with a floor learnt from the quietest of the first blocks and following the quiet ones. A burst has 64 samples of pre-roll and closes after 6 quiet blocks.
- **Minimum.** A burst with fewer than 3 loud blocks goes back unseen. The receiver's noise made thousands of one-block blips a second, and nothing of interest is that short.
- **Cost.** Whole blocks go at once from the 8-bit items, with the power summed in integers. That is much cheaper than sample by sample, which left the decoders too little CPU and let the pool run dry ([Results](#results)).

:::{dropdown} Detector build
The detector is in `src/narrow.c` and is built with `-O2`.
:::

### 802.15.4 preamble sightings

The survey cannot decode an 802.15.4 frame: it keeps some 30 to 50 us of one at 80 MS/s, three times that at 40. But a frame begins with 8 equal symbols of 16 us, and the follow mode uses them.

- The PHY counts those symbols in a row in any burst of the survey on the channel grid, also in bursts too short to hold a frame.
- Three or more are a sighting; two are half a one.
- One symbol matches by chance some 4e-4 of the time.
- It takes a whole sighting on a channel to go there.

How the follow mode picks a channel and how long it stays, with its measurements, is in [pcap internals](../apps/pcap-internals.md#following-802154). 
:::{dropdown} Follow mode symbols
The PHY call is `ieee154_phy_rx_preamble_run_i()`, the mode `PCAP_MODE_F_FOLLOW` (`src/follow.c`), the survey's decoder `src/decoder.c`.
:::

### Decoders

The decoder thread takes each burst through these, in order:

1. Bluetooth LE ([Bluetooth LE gates](#bluetooth-le-gates));
2. IEEE 802.15.4 ([IEEE 802.15.4 from the bank and at 2 MS/s](#ieee-802154-from-the-bank-and-at-2-mss));
3. wideband bursts and runs, which go out as burst records;
4. what no decoder claimed goes to the [generic analysis](#generic-analysis).

#### Bluetooth LE gates

A burst reaches the Bluetooth LE decoder only when it passes these gates:

- **Frequency.** The burst's frequency is a channel of the grid, within 500 kHz. That holds at 4 MS/s for LE 1M and 2M and at 2 MS/s for LE 1M.
- **Length.** Its loud part is at least 64 us long and at most 2400 us, unless the burst was cut.
- **Correlation.** Its correlation one sample apart over its power above the floor is high enough, by the thresholds below.

| Where | Threshold | Why |
| --- | --- | --- |
| Channel mode | above 0.45 | a Wi-Fi edge in the channel is near 0 |
| A bank's bin | above 0.75 | the bin's own filter correlates a band filling it to some 0.7 |
| LE 1M pass at 4 MS/s | above 0.85 | LE 1M keeps 0.95 |
| LE 2M pass at 4 MS/s | below 0.92 | |

:::{dropdown} Figures behind the thresholds
- The bank's threshold: a band filling the bin, simulated through the prototype, gives 0.69 to 0.72 (D (simulated)). Wi-Fi, measured, gives 0.6 to 0.9. Bluetooth LE at 2 samples a symbol (LE 2M at 4 MS/s, LE 1M at 2 MS/s) keeps 0.78 to 0.88.
- The LE 1M pass, from a 40 MS/s survey: every one of 437 packets was above 0.9 (M). 58 % of the other bursts, which held most of the decoder's time, were below 0.85 (M).
- Without the gates the decoder spent 98 000 cycles a burst on noise and lost a tenth of them (M). The 40 MS/s survey lost a third of its bursts (M).
- The decoder is `src/dec_ble.c`.
:::

#### IEEE 802.15.4 from the bank and at 2 MS/s

The decoder uses the PHY of [IEEE 802.15.4](ieee802154.md) on a channel of the grid (2405 + 5 n MHz), for bursts of 300 to 4500 us.

- **From the bank.** At 4 MS/s it decodes from a bin. The channels between two bins, odd MHz with an even center, come from the two neighbours combined. Checked with a tone between two bins and with frames through the bank: 6 of 6 combined, 0 of 6 from either bin alone (M).
- **At 2 MS/s.** The channel mode's 2 MS/s are read at 4 MS/s with every other sample interpolated. Simulated from the C6's 40-input boxcar at any offset to the chips, the PHY decodes that down to 6 dB as from 4 MS/s, D (simulated).
- **Carrier offset.** There it comes from the phase over the frame less what its decoded chips turn. It is within 1 kHz (M), where the usual estimate misses by tens of kHz on boxcar samples.

:::{dropdown} Combining two bins and reading at 2 MS/s
- The decoder is `src/dec_wpan.c`, the PHY `lib/ieee802154/ieee154_phy.c` with receiver instances.
- Two neighbours combine as `z[m] = y_k[m] (-j)^m + y_(k+1)[m] j^m`, with m the absolute frame index: the bank keeps absolute phase (`esdr_pfb.h`).
- The interpolated sample is the cubic midpoint `(9 (x[m] + x[m+1]) - x[m-1] - x[m+2]) / 16`.
- The carrier offset uses O-QPSK as MSK: chip j turns the phase by (-1)^(j+1) c[j] c[j-1] times 90 degrees. The usual estimate is the squared phase step a chip.
:::

#### The angle step

The decoders compute the angle of each sample step with `dec_angle()` of `dec_util.h`, a sample at a time. It normalizes with one count of leading zeros and takes the quotient where it is fastest.

:::{dropdown} Angle step per chip
- On RISC-V without Zbb the count comes from the float's exponent, because `__builtin_clz()` is a library call there.

| Chip | Quotient | Decoder time on a fixed stream | Grade |
| --- | --- | --- | --- |
| RISC-V (ESP32-P4) | a reciprocal in a table with one correction, which beat `divu` | the P4's Bluetooth LE decoder 16.5 against 20.0 ms on 108016 samples | M |
| ESP32-S3 | `quou`, where the division won | 21.1 against 23.3 ms | M |
:::

### Generic analysis

What no decoder claimed goes to the generic analysis. It runs in a thread of its own at the lowest priority, time-sliced with the shell, with a queue of an eighth of the pool. It takes the time left over and never holds the decoders up.

- **Bursts that fill the channel.** A burst whose correlation one sample apart is below 0.5 of its power above the floor, that power at least the floor's, fills the channel. The analysis found such bursts unknown or wideband (median bandwidth 1.8 MHz of 2, M, [bench notes](../apps/pcap-internals.md#detector-bench-notes)), so it goes out as a wideband record unanalyzed.
- **No room.** A burst the queue has no room for goes out with the detector's metadata only.

The analysis finds, in this order:

1. center and occupied bandwidth from an averaged spectrum;
2. a refinement;
3. the modulation, symbol rate and bits, from at most 8192 samples of the loud part. The record's duration and power cover all of it.

The modulation classes and the fields of the burst record are in the [pcap](../../apps/pcap/README.rst) README.

**Refinement** follows a rule: "only channelize further if the bandwidth of the signal is sufficiently small after the previous channelization, recursively". While the signal fills less than a quarter of the rate, the analysis repeats three steps down to 62.5 kS/s. It mixes to its center, decimates by two through a half-band stage and measures again.

:::{dropdown} Generic analysis symbols
- The analysis is `src/dec_generic.c` and `src/refine.c`. A skipped burst carries `PCAP_BF_SKIPPED`.
- The symbol grid's search is `try_fsk()`.
:::

## Use it

Run the modes of [pcap](../../apps/pcap/README.rst) on the WHY2025 badge's shell: `pcap start survey` for the filterbank survey, `pcap start channel` for one channel at 2 MS/s, `pcap start follow` for the follow mode. `pcap stats` shows the counters, and `pcap dec` picks the decoders. The host tool `apps/pcap/tools/esdr_gr_pcap.py` runs the same detector and decoders on a wideband stream.

## Where it runs

| Where | What runs | Code |
| --- | --- | --- |
| ESP32-P4 with the ESP32-C6 as radio | survey and channel mode, detectors, decoders, analysis | [pcap](../../apps/pcap/README.rst) |
| MicroPython boards | the same channel detector and decoders | `cmod/esdr_pcap_core.c` ([micropython](../../apps/micropython/README.rst)) |
| Host | the same, every channel of a wideband stream | `apps/pcap/tools/esdr_gr_pcap.py` ([pcap](../../apps/pcap/README.rst)) |

How the host tool merges the records of several channels of one stream is in the [pcap](../../apps/pcap/README.rst) README.

## Limits

- Width sorting is off at 40 MS/s. On the bench it found few wide windows (M, [bench notes](../apps/pcap-internals.md#detector-bench-notes)), and since the link was not the limit it could not lower the threshold the CPU holds.
- The survey keeps too little of an 802.15.4 frame to decode it ([802.15.4 preamble sightings](#802154-preamble-sightings)).

## Results

Cost on the P4, in cycles per burst, from [Measurements on the badge](../apps/pcap-internals.md#measurements-on-the-badge):

| Burst | Cycles | Grade |
| --- | --- | --- |
| A survey burst, analyzed | 0.4 M | M |
| A channel mode burst of some 350 us, analyzed | 1.4 M | M |
| A 2048-sample 2FSK burst, analyzed | 1.9 M | M |
| The decoders and the analysis inline, in the channel mode | 2.6 M | M |

- In the 2FSK burst the symbol grid's search takes 1.1 M, the phase steps 0.27 M and the spectrum 0.18 M (M).
- With the analysis inline the channel mode lost nine bursts in ten (M).
- A judged point of the width sorting costs 103 cycles, and the sorting 5 to 12 % of the C6's CPU on the badge (M).
- The channel detector takes 25 % of the CPU at 2 MS/s (M, [bench notes](../apps/pcap-internals.md#detector-bench-notes)).

## Further reading

- **Use it:** [pcap](../../apps/pcap/README.rst): the modes, the burst record and the host tool.
- **Go deeper:** [pcap internals](../apps/pcap-internals.md): threads, burst pool and the follow mode.
- **Go deeper:** [Gapless receive](../samples/rings-c6.md): the C6 ring and its burst gating.
- **Evidence:** [Measurements on the badge](../apps/pcap-internals.md#measurements-on-the-badge): the bench runs behind the costs.

<!-- nav-start -->
Previous: [GFSK and Bluetooth LE](gfsk.md) · Up: [Modulation and coding](index.md) · Next: [QAM and OFDM](qam-ofdm.md)
<!-- nav-end -->
