# Receiver tasks

<!-- nav-start -->
Previous: [Modulation and coding](index.md) · Up: [Modulation and coding](index.md) · Next: [Channelizer](channelizer.md)
<!-- nav-end -->

This page names the tasks every receiver in this part solves: detection, carrier offset, timing, framing, unknown signals and error correction. You learn which page covers each task and the ideas those pages rely on. Read [The radio](../radio/index.md) and [Samples in and out](../samples/index.md) first.

## Concept

### Fundamentals

The pages rely on these ideas; each is explained where it is used.

- **Complex baseband.** Every receiver here starts from I/Q samples around the LO ([The radio](../radio/index.md)).
- **Channels.** A channelizer splits one wideband stream into a grid of equally spaced channels, so that one receiver watches many ([Channelizer](channelizer.md)).
- **Phase-difference discriminator.** The imaginary part of a sample times the conjugate of an earlier one measures the phase step between them. Its sign is a hard decision per chip or bit, and a carrier offset only biases it ([IEEE 802.15.4](ieee802154.md), [GFSK and Bluetooth LE](gfsk.md)).
- **O-QPSK as MSK.** Half-sine O-QPSK turns the carrier phase by plus or minus 90 degrees each chip period, so the discriminator recovers its chips without carrier recovery ([IEEE 802.15.4](ieee802154.md#o-qpsk-as-msk)).
- **Single carrier and OFDM.** Single-carrier QAM sends shaped symbols on one carrier. OFDM sends them on subcarriers, each symbol with a cyclic prefix, with pilot symbols for the channel ([QAM and OFDM](qam-ofdm.md)).
- **MER.** The modulation error ratio a link reaches caps the constellation it can carry ([MER ceilings](qam-ofdm.md#mer-ceilings)).
- **Codes.** A frame's payload travels under an error correcting code or a CRC alone ([Error correction](fec.md)).

### Receiver tasks

Every receiver in this part solves the same tasks. The pages name them as follows.

#### Detection

Finding when, and on which channel, a signal is on the air:

- the wideband and per-channel power gates of the [Channelizer](channelizer.md);
- the survey assembler and the channel detector of [Burst gating and detection](burst-gating.md);
- the preamble hunt of [IEEE 802.15.4](ieee802154.md#receive-chain), and its preamble sightings in [Burst gating and detection](burst-gating.md#802154-preamble-sightings);
- the squelch and burst edge of the Ubertooth demodulator, and the access code search of the MicroPython receiver ([GFSK and Bluetooth LE](gfsk.md));
- the Schmidl-Cox preamble search of [QAM and OFDM](qam-ofdm.md).

#### Carrier offset

The two ends' crystals differ, so every receiver meets a carrier offset:

- the 802.15.4 discriminator is only biased by it ([IEEE 802.15.4](ieee802154.md#o-qpsk-as-msk));
- the pcap decoder estimates it from the decoded chips ([Burst gating](burst-gating.md#ieee-802154-from-the-bank-and-at-2-mss));
- the MicroPython receiver takes it from the access code ([GFSK and Bluetooth LE](gfsk.md));
- QAM estimates it from the preamble and derives the sample clock offset from it;
- OFDM takes it from the preamble's phase and tracks the residual from its pilots ([QAM and OFDM](qam-ofdm.md#carrier-offset-and-sample-clock-drift)).

#### Timing

Sampling each symbol at the right instant:

- two phase trackers in [IEEE 802.15.4](ieee802154.md#receive-chain);
- the slicer's sampling phase and early/late sums in [GFSK and Bluetooth LE](gfsk.md);
- the fine timing and the sample clock drift correction of OFDM ([QAM and OFDM](qam-ofdm.md#receiver)).

#### Framing

Finding where a frame's bits start and what they mean:

- the SFD, PHR and length byte of [IEEE 802.15.4](ieee802154.md#receive-chain); <!-- hex-ok -->
- the access address, dewhitening and CRC of Bluetooth LE ([GFSK and Bluetooth LE](gfsk.md#bluetooth-le-from-channelizer-captures));
- the link's headers with their CRC-16 ([QAM and OFDM](qam-ofdm.md)).

#### Unknown signals

Describing what no decoder knows: center, bandwidth, modulation and symbol rate, in the generic analysis of [Burst gating and detection](burst-gating.md#generic-analysis).

#### Error correction

Recovering from bit errors, or at least detecting them: the codes of [Error correction](fec.md), and the CRCs every framing above ends with.

## Use it

Pick the page for your task:

| Your task | Page |
| --- | --- |
| Watch many channels at once | [Channelizer](channelizer.md) |
| Receive or send IEEE 802.15.4 | [IEEE 802.15.4](ieee802154.md) |
| Demodulate GFSK or Bluetooth LE | [GFSK and Bluetooth LE](gfsk.md) |
| Cut bursts out of a stream and classify them | [Burst gating and detection](burst-gating.md) |
| Run a packet link on one carrier or OFDM | [QAM and OFDM](qam-ofdm.md) |
| Choose a code for the link | [Error correction](fec.md) |

## Further reading

- **Use it:** [IEEE 802.15.4](ieee802154.md): a software O-QPSK radio, its driver and its ACKs.
- **Go deeper:** [Burst gating and detection](burst-gating.md): detectors, decoders and the generic analysis.
- **Go deeper:** [QAM and OFDM](qam-ofdm.md): a packet link with two PHYs and a MAC.
- **Look up:** [Glossary](../glossary.md): the terms of this part.

<!-- nav-start -->
Previous: [Modulation and coding](index.md) · Up: [Modulation and coding](index.md) · Next: [Channelizer](channelizer.md)
<!-- nav-end -->
