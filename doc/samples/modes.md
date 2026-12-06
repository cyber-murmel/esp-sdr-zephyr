# Operating modes

<!-- nav-start -->
Previous: [The sample chain](chain.md) · Up: [Samples in and out](index.md) · Next: [Snapshots](snapshots.md)
<!-- nav-end -->

Three independent axes tell how a radio runs: how samples reach memory, what the chip does to them and what the app needs. This page lists every value on each axis and the chips that have it. A page or an app names one value per axis instead of describing the combination.

## How to read it

The **{term}`acquisition mode`** says how samples reach memory. A {term}`snapshot` is one capture, written into a {term}`bank` by the {term}`dump engine`. A {term}`triggered snapshot` is cut from a {term}`ring` around a trigger. A {term}`stream` is {term}`gapless` and ring-based. A {term}`paced stream` is one where the CPU moves each sample through registers.

The transmit side has three modes:

- {term}`snapshot play`: one waveform from a bank, once.
- {term}`loop transmit`: a waveform that repeats.
- {term}`stream transmit`: gapless, from the host or from a ring.

The **{term}`pre-processing`** says what the chip does to the samples before they leave. They stay {term}`raw`, are decimated, are cut by {term}`burst gating` to the intervals that hold a signal, are split into channels ({term}`channelized`) or are {term}`demodulated`. Steps combine with "+", as in "channelized + burst gating". A {term}`burst` here is a signal on air (a packet or one transmission), not a snapshot.

The **{term}`app type`** is set by what the app's main use needs. A {term}`standalone` app needs no host. A {term}`host-assisted` app demodulates or decodes on the chip and the host completes it. A {term}`radio interface` moves raw sample streams to or from the host, with at most decimation or interpolation. The type of every app is in [Apps](../apps/index.md#apps-per-chip).

## Acquisition mode

| Value | What it means | Chips | Page |
|---|---|---|---|
| snapshot | one capture into a bank | ESP32, S3, C5, C6, S31 | [Snapshots](snapshots.md) |
| triggered snapshot | snapshots cut from a ring around a trigger | C6, MCH2022 ESP32 | [Snapshots](snapshots.md#triggered-snapshots) |
| stream | gapless, ring-based | S3, C6, C5, S31, with rates in the list below (M) | [Gapless receive](rings.md) |
| paced stream | the CPU moves each sample through registers | C5, C6, S31 (transmit only on the S31) | [Paced streams](paced.md) |
| snapshot play | one waveform from a bank, once | S3 | [Transmit](transmit.md#snapshot-play-and-loop-transmit-on-the-esp32-s3) |
| loop transmit | a waveform held in memory repeats | S3, C5, S31 | [Transmit](transmit.md) |
| stream transmit | gapless, from the host or a ring | S3, S31 | [Transmit](transmit.md#gapless-streaming) |

Stream rates per chip (M):

- S3: 16 MS/s.
- C6: 80 or 40 MS/s.
- C5: 40 MS/s, 4+4.
- S31: dump ring 20 MS/s; diag16 up to 40 MS/s; `wide4` 80 MS/s, 4+4.

## Pre-processing

| Value | What it means | Chips | Page |
|---|---|---|---|
| raw | the samples as the engine delivers them | ESP32, S3, C5, C6, S31 | [Snapshots](snapshots.md#capture-modes) |
| decimated, snapshots | low-pass filter, then every M-th sample (CIC or boxcar) | S3, ESP32, C5, C6, S31 | [Snapshots](snapshots.md#capture-modes) |
| decimated, rings | the same, on a ring | S3 (ring FIR), C5, S31 (ring decimator) | [Gapless receive](rings.md) |
| decimated, paced | boxcar of the paced samples | C5, C6 | [Paced streams](paced.md#boxcar-decimation-and-rates) |
| burst gating | keeps only the intervals with a signal, found with the IQ estimator | C6 | [Gapless 80 MS/s on the C6](rings-c6.md#burst-gating-by-the-iq-estimator) |
| channelized | the band split into channels on the chip | S3 (with burst gating), P4 (filterbank over the C6 stream) | [Channelizer](../modem/channelizer.md) |
| demodulated | symbols or bits instead of samples | S3 (Ubertooth demodulator, 802.15.4), P4 (pcap decoders) | [IEEE 802.15.4](../modem/ieee802154.md) |

## App type

| Value | What it means | Apps | Page |
|---|---|---|---|
| standalone | needs no host | micropython, capture, rfprobe, link, wpan, zstack | [Apps](../apps/index.md#apps-per-chip) |
| host-assisted | demodulates or decodes on the chip, the host completes it | ubertooth, pcap, chancap | [Apps](../apps/index.md#apps-per-chip) |
| radio interface | moves raw sample streams to or from the host | vrt_49_2, stream, osmosdr, osmosdr serial | [Apps](../apps/index.md#apps-per-chip) |

## Details

- Snapshots hold at most 16380 samples. The C6 takes them at 80 MS/s only. The triggered snapshots are enabled with `ESDR_MODE_TRIGGER`.
- Streams per chip: the S3's dump-engine ring, the C6's gapless ring, the C5's diagnostic-bus ring, and on the S31 the dump ring, the diag16 ring and `wide4`. The rate of each ring is in the table of [Gapless receive](rings.md#per-chip), and the best per board in [Sample rates per board](rates.md).
- Decimation is described in [Paced streams](paced.md#boxcar-decimation-and-rates) for the paced case.
- Burst gating is also in [Burst gating and detection](../modem/burst-gating.md).
- Demodulation is also in [GFSK and Bluetooth LE](../modem/gfsk.md).

## Further reading

- **Use it:** [Apps](../apps/index.md#apps-per-chip): the type of every app.
- **Go deeper:** [Gapless receive](rings.md): the ring of each chip.
- **Look up:** [Sample rates per board](rates.md): the rates of every path.

<!-- nav-start -->
Previous: [The sample chain](chain.md) · Up: [Samples in and out](index.md) · Next: [Snapshots](snapshots.md)
<!-- nav-end -->
