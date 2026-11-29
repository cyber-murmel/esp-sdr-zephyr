# Samples in and out

<!-- nav-start -->
Previous: [Coexistence](../radio/coexistence.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Operating modes](modes.md)
<!-- nav-end -->

Part 2 takes the samples from the ADC and the DAC of [The radio](../radio/index.md) to the host
and back. It covers the sample words, the hardware that moves them, the memory that hardware takes
and the paths each chip offers. [Modulation and coding](../modem/index.md) starts from the complex
baseband samples this part delivers.

```{include} _index/01-digital-chain.md
```

```{include} _index/02-words-and-hardware.md
```

```{include} _index/03-sram-bank-ownership.md
```

```{include} _index/04-radio-without-wifi-paths.md
```

## Pages in this part

The pages run from the engine's paths (snapshots, rings and loop transmit) to the CPU-paced paths
and then to the links that carry samples to a host.

- [Operating modes](modes.md): the three axes of how a radio runs (acquisition mode,
  pre-processing, app type) and the chips that have each value.
- [Snapshots](snapshots.md): snapshots, their lengths, rates and modes, and the C6's
  triggered snapshots.
- [Gapless receive](rings.md): the rings that stream gapless on each chip.
- [Transmit](transmit.md): loop transmit, gapless streaming, the carrier and the turnaround.
- [Paced streams](paced.md): receive and transmit paced by the CPU through two registers.
- [Sample rates per board](rates.md): the rates of every board side by side, and every path's figures per chip.
- [Host transports](transports.md): the links to a host and what each carries.

```{toctree}
:maxdepth: 1
:hidden:

modes
snapshots
rings
transmit
paced
rates
transports
```

<!-- nav-start -->
Previous: [Coexistence](../radio/coexistence.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Operating modes](modes.md)
<!-- nav-end -->
