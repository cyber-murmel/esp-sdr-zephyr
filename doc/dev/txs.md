# Transmit stream library (lib/esp_sdr/src/txs)

<!-- nav-start -->
Previous: [wpan sniffer measurements](wpan-sniffer-measurements.md) · Up: [Reference](index.md) · Next: [Transmit stream: the library](txs-library.md)
<!-- nav-end -->

Status: built; tested on native_sim (`tests/unit/txs`). The library of the gapless I/Q transmit stream: the parts that need no hardware, in plain C. Read this page to find its subpages.

## Overview

The library of the gapless I/Q transmit stream (design: the S31 transmit stream plan): the parts
that need no hardware. Plain C, no Zephyr kernel calls, tested on native_sim (`tests/unit/txs`). The
CPU1 thread and the ownership writes are in `apps/vrt_49_2` (`src/tx_stream.c`), which calls into it.

## Subpages

The page has these subpages:

- [Transmit stream: the library](txs-library.md): the headers, threading, placement and the cycle notes.
- [Transmit stream: board findings](txs-board-findings.md): what the board showed, the dump engine and its groups, the end of a run.
- [Transmit stream: network protocol and Soapy](txs-network.md): the network protocol and the esdr module's transmit stream.
- [Transmit stream: the board side](txs-board-side.md): the app side in apps/vrt_49_2.

```{toctree}
:maxdepth: 1
:hidden:

txs-library
txs-board-findings
txs-network
txs-board-side
```

<!-- nav-start -->
Previous: [wpan sniffer measurements](wpan-sniffer-measurements.md) · Up: [Reference](index.md) · Next: [Transmit stream: the library](txs-library.md)
<!-- nav-end -->
