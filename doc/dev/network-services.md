# Network services on the S31 loader

<!-- nav-start -->
Previous: [Transmit stream: the board side](txs-board-side.md) · Up: [Reference](index.md) · Next: [Network services: network host and MCUmgr](network-services-host.md)
<!-- nav-end -->

Status: phases 1 to 4 are built and run on the CoreBoard; phase 5 (SFTP) was dropped and phase 6 decided against. This page records the choices of each phase, for the S31 loader's network host.

## Overview

The ESP32-S31 CoreBoard's loader is a network host: Ethernet, addresses and a name, as the
base for SSH, MCUmgr and file transfer. This page records the choices of each phase, as they stand now. Phases
1 to 4 are built and run on the CoreBoard (the HIL suite `apps/multiapp/pytest/test_multiapp_s31.py`, 41 tests); phase 5 (SFTP)
was dropped and phase 6 (the Ethernet streamers as extensions) decided against ([Phases 5 and 6](network-services-repl.md#phases-5-and-6-decided-against-2026-11-27)).

## Subpages

The page has these subpages:

- [Network services: network host and MCUmgr](network-services-host.md): phases 1 and 2: buffers and memory placement, board findings, the signing key, MCUmgr over UDP and signed extensions.
- [Network services: the SSH server](network-services-ssh.md): phase 3: the Zephyr server and its patches, keys, sessions and the console mux, what is refused, costs and tests.
- [Network services: MicroPython over SSH and what was left out](network-services-repl.md): phase 4 (the REPL over SSH), the design for binding the fast receive hook at run time, and phases 5 and 6 (decided against).

```{toctree}
:maxdepth: 1
:hidden:

network-services-host
network-services-ssh
network-services-repl
```

<!-- nav-start -->
Previous: [Transmit stream: the board side](txs-board-side.md) · Up: [Reference](index.md) · Next: [Network services: network host and MCUmgr](network-services-host.md)
<!-- nav-end -->
