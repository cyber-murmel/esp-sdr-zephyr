# Samples in and out

<!-- nav-start -->
Previous: [Coexistence](../radio/coexistence.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [The sample chain](chain.md)
<!-- nav-end -->

This part takes samples from the ADC and the DAC of [The radio](../radio/index.md) to a host and back. You learn which sample paths each chip offers and which link carries them. [Modulation and coding](../modem/index.md) starts from the complex baseband samples this part delivers.

## Start here

- Stream samples to a host: [Host transports](transports.md) lists the links, [Sample rates per board](rates.md) the rates.
- Pick a path for a chip: [Operating modes](modes.md) names every acquisition mode and the chips that have it.
- Understand the chain: [The sample chain](chain.md) explains the sample word, the hardware and the memory it takes.
- Capture one burst: [Snapshots](snapshots.md) covers one-shot and triggered captures.
- Receive without gaps: [Gapless receive](rings.md) leads to the ring of each chip.
- Transmit: [Transmit](transmit.md) covers loop transmit, streaming and the carrier.

## Paths per chip

| Chip | Snapshots | Gapless receive | Transmit | Paced streams |
|---|---|---|---|---|
| ESP32-S3 | yes | yes | loop, snapshot play, streaming | no |
| ESP32-C6 | yes, also triggered | yes | paced only | receive and transmit |
| ESP32-C5 | yes | yes | loop | receive and transmit |
| ESP32-S31 | yes | yes | loop, streaming, carrier | transmit only |
| ESP32 (classic) | yes | no | none | no |

## Pages in this part

1. [The sample chain](chain.md): the sample word, the hardware, the memory it takes and the radio without the Wi-Fi driver.
2. [Operating modes](modes.md): the three axes of how a radio runs and the chips that have each value.
3. [Snapshots](snapshots.md): lengths, rates and modes of a capture, and the C6's triggered snapshots.
4. [Gapless receive](rings.md): the rings that stream gapless on each chip.
5. [Transmit](transmit.md): loop transmit, gapless streaming, the carrier and the turnaround.
6. [Paced streams](paced.md): receive and transmit paced by the CPU.
7. [Sample rates per board](rates.md): every board's rates side by side.
8. [Host transports](transports.md): the links to a host and what each carries.

## Sample word formats

The layout of a sample word per chip is in [The sample chain](chain.md#sample-word-formats).

```{toctree}
:maxdepth: 1
:hidden:

chain
modes
snapshots
rings
transmit
paced
rates
transports
```

<!-- nav-start -->
Previous: [Coexistence](../radio/coexistence.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [The sample chain](chain.md)
<!-- nav-end -->
