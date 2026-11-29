# Operating modes

<!-- nav-start -->
Previous: [Samples in and out](index.md) · Up: [Samples in and out](index.md) · Next: [Snapshots](snapshots.md)
<!-- nav-end -->

How a radio runs is told by three independent axes. A page or an app names a value on each axis
instead of describing the whole combination in its own words.

The **{term}`acquisition mode`** says how samples reach memory. A {term}`snapshot` is a one-shot
capture into a {term}`bank` by the {term}`dump engine`, at most 16380 samples. A
{term}`triggered snapshot` is cut from a {term}`ring` around a trigger. A {term}`stream` is
{term}`gapless` and ring-based. A {term}`paced stream` is one where the CPU moves each sample
through registers. The transmit side has {term}`snapshot play` (one waveform from a bank, once),
{term}`loop transmit` (a waveform that repeats) and {term}`stream transmit` (gapless, from the
host or from a ring).

The **{term}`pre-processing`** says what the chip does to the samples before they leave: they
stay {term}`raw`, are decimated, are cut to the intervals that hold a signal ({term}`burst gating`),
are split into channels ({term}`channelized`) or are {term}`demodulated`. The steps may be
combined and are then written with "+", for example "channelized + burst gating". A
{term}`burst` here is a signal on air (a packet or one transmission), not a snapshot.

The **{term}`app type`** is set by what the app's main use needs. A {term}`standalone` app needs no
host. A {term}`host-assisted` app demodulates or decodes on the chip and the host completes it.
A {term}`radio interface` moves raw sample streams to or from the host, with at most decimation or
interpolation. The type of every app is in the table of [Apps](../apps/index.md#apps-per-chip).

| Axis | Value | What it means | Page | Chips |
|---|---|---|---|---|
| Acquisition mode | snapshot | one capture into a bank, at most 16380 samples | [Snapshots](snapshots.md) | ESP32, S3, C5, C6 (80 MS/s only), S31 |
| Acquisition mode | triggered snapshot | snapshots cut from a ring around a trigger (`ESDR_MODE_TRIGGER`) | [Snapshots](snapshots.md#triggered-snapshots) | C6, MCH2022 ESP32 |
| Acquisition mode | stream | gapless, ring-based | [Gapless receive](rings.md) | S3 (dump engine ring, 16 MS/s), C6 (80 or 40 MS/s), C5 (diag ring, 40 MS/s, 4+4), S31 (dump ring 20 MS/s; diag16 up to 40 MS/s; `wide4` 80 MS/s, 4+4) |
| Acquisition mode | paced stream | the CPU moves each sample through registers | [Paced streams](paced.md) | C5, C6, S31 (transmit only on the S31) |
| Acquisition mode (transmit) | snapshot play | one waveform from a bank, once | [Transmit](transmit.md#snapshot-play-and-loop-transmit-on-the-esp32-s3) | S3 |
| Acquisition mode (transmit) | loop transmit | a waveform held in memory repeats | [Transmit](transmit.md) | S3, C5, S31 |
| Acquisition mode (transmit) | stream transmit | gapless, from the host or a ring | [Transmit](transmit.md#gapless-streaming) | S3, S31 |
| Pre-processing | raw | the samples as the engine delivers them | [Snapshots](snapshots.md#capture-modes) | ESP32, S3, C5, C6, S31 |
| Pre-processing | decimated | low-pass filter, then every M-th sample (CIC or boxcar) | [Snapshots](snapshots.md#capture-modes), [Paced streams](paced.md#boxcar-decimation-and-rates) | S3 (snapshots, ring FIR); ESP32, C5, C6, S31 (snapshots); C5 (ring); S31 (ring decimator); C5, C6 (paced) |
| Pre-processing | burst gating | keeps only the intervals with a signal, found with the IQ estimator | [Gapless 80 MS/s on the C6](rings-c6.md#burst-gating-by-the-iq-estimator), [Burst gating and detection](../modem/burst-gating.md) | C6 |
| Pre-processing | channelized | the band split into channels on the chip | [Channelizer](../modem/channelizer.md) | S3 (channelized + burst gating), P4 (filterbank over the C6 stream) |
| Pre-processing | demodulated | symbols or bits instead of samples | [IEEE 802.15.4](../modem/ieee802154.md), [GFSK and Bluetooth LE](../modem/gfsk.md) | S3 (Ubertooth demodulator, 802.15.4), P4 (pcap decoders) |
| App type | standalone | needs no host | [Apps](../apps/index.md#apps-per-chip) | micropython, capture, rfprobe, coexbench, link, wpan, zstack |
| App type | host-assisted | demodulates or decodes on the chip, the host completes it | [Apps](../apps/index.md#apps-per-chip) | ubertooth, pcap, chancap |
| App type | radio interface | moves raw sample streams to or from the host, at most decimation or interpolation | [Apps](../apps/index.md#apps-per-chip) | vrt_49_2, stream, osmosdr, osmosdr_serial, osmosdr_bridge, osmosdr_hs |

<!-- nav-start -->
Previous: [Samples in and out](index.md) · Up: [Samples in and out](index.md) · Next: [Snapshots](snapshots.md)
<!-- nav-end -->
