.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_rxbench:

#####################
ESP-SDR receive bench
#####################

.. nav-start

Previous: `PTP chain internals <../../../doc/apps/ptp-chain-internals.md>`__ · Up: `Apps <../../../doc/apps/index.md>`__ · Next: `Receive bench internals <../../../doc/apps/rxbench-internals.md>`__

.. nav-end

A bench for UDP receive on the ESP32-S31-Function-CoreBoard's gigabit Ethernet, with the network
stack out of the way. Read it to build the image, send a stream from a Linux host and read the loss
counters. You need the board and the host on one gigabit LAN.

Overview
********

The MAC driver's receive hook (``CONFIG_ETH_DWMAC_RX_FAST``, ``<zephyr/drivers/ethernet/eth_dwmac_fast.h>``)
sees each frame in the receive interrupt, before a ``net_pkt`` exists.

- The hook takes UDP/IPv4 and UDP/IPv6 unicast to port **4993**, and only that. It parses the
  headers of the raw frame.
- It puts the buffer on a lock-free single producer single consumer ring and wakes a consumer
  thread pinned to CPU 1.
- The consumer checks a 32-bit sequence number and a 4 byte pattern in each payload. It counts
  packets, bytes, gaps, duplicates and out-of-order packets, and gives the buffer back.
- Everything else takes the stack's usual path: ARP, neighbour discovery, ICMP, DHCP and other
  ports. The board keeps its normal IPv4/IPv6 stack beside the hook.

The purpose is feeding I/Q samples from a host to the S31 for transmission. 8+8 bit at 20 MS/s is
320 Mb/s, and at 40 MS/s 640 Mb/s. The zperf receive through the whole stack peaks at 244 Mb/s. The
transmit stream built on this hook is ``apps/vrt_49_2``.

Hardware
********

- The ESP32-S31-Function-CoreBoard, on a gigabit LAN with the host.
- A Linux host with gcc, for the sender ``tools/udp_tx.c``.

Build and flash
***************

On the board (the numbers are in ``prj.conf`` and ``Kconfig``):

.. code-block:: console

   west build -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild tests/bench/rxbench

- The image boots through MCUboot, built by sysbuild. ``west flash`` writes MCUboot and the signed
  image into slot 0 (`Flash layout <../../../doc/dev/flash-layout.md>`__;
  `Build and flash <../../../doc/apps/build-and-flash.md>`__ has the release image and recovery).
- The image is signed with MCUboot's public development key unless
  ``-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>`` names another.
- The image has no software reset (no ``kernel reboot``), and a fatal error halts. The
  `internals <../../../doc/apps/rxbench-internals.md>`__ say why and how to add one.
- The build checks that the receive buffer pool covers the DMA ring, the app's ring and 16 buffers
  for the stack. The sums and the RAM they cost are in the `internals <../../../doc/apps/rxbench-internals.md>`__.

The host tool (gcc, Linux):

.. code-block:: console

   gcc -O2 -Wall -Wextra -pthread -o udp_tx tools/udp_tx.c -lm
   ./udp_tx --selftest              # loopback: IPv6, IPv4, GSO, rate accuracy, refusals

Usage
*****

Shell on the board
==================

``rxb start [full]``
    Takes the counters as the baseline, starts taking frames and prints the addresses to send to.
    The payload check is sparse by default; ``full`` reads every byte (see Output format).

``rxb stat``
    Prints the fields listed under Output format.

``rxb stop``
    Stops counting. The port stays claimed: its frames are dropped in the interrupt (and counted),
    not passed to the stack, which would answer each one with an ICMP port unreachable.

Run it
======

1. Connect the host and the board on the gigabit LAN, flash, open the console. The log says
   ``rxbench ...``; ``net iface`` shows the addresses. Ping the board from the host first. This
   also teaches the switch the board's MAC (see Safety on the LAN).
2. ``rxb start`` on the board prints its addresses. IPv6 is the preferred way. A link-local address
   needs the interface on the host:

   .. code-block:: console

      ./udp_tx -r 300 -t 10 fe80::...%<interface>       # 300 Mb/s of payload, 10 s
      ./udp_tx -4 -r 300 -t 10 <board IPv4 address>     # IPv4, 1440 byte payload
      ./udp_tx -r 600 -t 10 -G 8 fe80::...%<interface>  # 600 Mb/s with UDP GSO

3. ``rxb stat`` on the board during and after the run. The tool prints what it really sent:
   packets, rate over the true elapsed time and lateness of its batches. The board's packet total
   must match.
4. ``udp_tx`` takes the first IPv6 address of a name before any IPv4 one (``-4`` forces IPv4). It
   refuses multicast, broadcast, unspecified and IPv4-mapped IPv6 addresses.
5. Climb in steps of 100 Mb/s from 100 to 800 (Results has what the board did). Look for the first
   step where one of these rises:

   - ``lost``;
   - ``ring full drops``: the consumer is behind, so use a bigger ``CONFIG_APP_RXB_RING`` with
     more buffers;
   - ``refills found the pool empty``: use more buffers;
   - ``MAC missed frames`` or ``FIFO overflows``: the interrupt cannot keep up with the DMA.

Safety on the LAN
=================

- The board claims one thing: unicast UDP to its own MAC address and port 4993 (IPv4 or IPv6, no
  fragments, no IPv6 extension headers, no VLAN tag). Frames for any other port, multicast,
  broadcast, ARP, neighbour discovery, ICMP and DHCP are not claimed and take the stack's path.
- ``udp_tx`` sends only where told: one host on the command line, which must be unicast. It refuses
  multicast, broadcast, the unspecified address and IPv4-mapped IPv6, and the socket cannot
  broadcast either.
- ``udp_tx`` needs a rate (there is none by default). It stops by itself after ``-t`` seconds (10 by
  default). It refuses more than 1000 Mb/s on the wire and packets that would fragment on a 1500
  byte MTU.
- A claimed flood cannot starve ARP, neighbour discovery or ICMP, for three reasons:

  - They are not claimed: they reach the stack in the same interrupt.
  - The claimed frames never exceed the ring (32 buffers). A full ring drops in the interrupt
    instead of taking more of the pool. The build keeps 16 buffers beyond the DMA ring and the
    app's ring for the stack.
  - The consumer runs at priority 10 on CPU 1, under the network threads at priority 8 and the system work
    queue at priority 7. They preempt it.

- What is not protected: the MAC's DMA ring is one FIFO. When the interrupt cannot keep up and the
  descriptors run out, the MAC drops whatever arrives, ARP included. Stay below the rate where
  ``MAC missed frames`` rises.
- A stream at 600 Mb/s only goes from this host to this board. It is unicast to the board's MAC, so
  a switch forwards it to the board's port only, once it knows the MAC. The board must have sent
  something (ping it first): an unknown unicast address is flooded to all ports of a switch until
  learned.
- Do not point the stream at a router, a Wi-Fi bridge or a link shared with others. Do not run it
  through a link slower than 1 Gb/s.

Output format
*************

The payload is defined in ``src/rxb_proto.h``, shared by the board and the host tool.

- Bytes 0 to 3: the sequence number, big endian.
- From byte 4: the pattern ``A5 C3 5A 3C``, repeated to the end. A payload has at least 8 bytes.
- The board's check is sparse by default: the first pattern word and the last 4 bytes, a few cycles
  whatever the length. ``rxb start full`` reads every byte, about 4 cycles a byte: not for 600 Mb/s.

``rxb stat`` prints:

- the rate over the time since the last ``stat``: UDP payload and frame Mb/s, packets/s;
- totals, lost packets, duplicates and bad payloads;
- the hook's counts (ring full drops), the ring's high-water mark and the consumer's time per
  packet;
- interrupts and frames per interrupt;
- refills that found the pool empty, and frames the MAC dropped (DMA missed frame counter, FIFO
  overflow);
- CPU free per core, and the MMC receive counters since start.

``lost`` counts skipped numbers and ``ooo`` the late arrivals of some of those, so ``lost - ooo`` is
the net loss. The sequence accounting does not forget an outage. A pause in the stream counts as
the packets that did not come (``lost``). A sender that starts again from a lower number (more than
65536 behind) counts as a ``restart``, not as loss or reordering. ``rxb start`` begins a new run.

Read the CPU figures with care. ``rxb stat`` prints the mean of the time since the last ``stat``.
A 74 % / 63 % free reading (M) is that mean over an interval that was half idle, because the
stream ran for only part of it. The 48 % / 26 % under Results are what the cores had while the
800 Mb/s stream ran. "CPU free" is relative to a CPU that was idle at boot. The load threads are timed once, in the
first second, so a start under load does not change that baseline.

Results
*******

The values are in the `receive bench measurements <../../../doc/dev/rxbench-measurements.md>`__.
The run used IPv6 link-local, 8 s per step, 1420 byte payloads, ``udp_tx`` from the host and SMP
on.

- 100 to 800 Mb/s of UDP payload: 2,535,228 of 2,535,228 packets received over all steps, with 0
  lost, 0 bad and 0 duplicates (M).
- IPv4 at 300 Mb/s: 208,335 of 208,335 (M).
- At 800 Mb/s, 70423 packets/s: CPU free about 48 % and 26 % on the two cores (M).
- The MAC missed 0 frames and the FIFO overflowed 0 times (M).

Limitations
***********

- The app runs with SMP, the default. The one-core build, ``onecore.conf`` with ``CONFIG_SMP=n``,
  compiles. It has not been run on the board (not measured).
- The ``txmem.conf`` build in the transmit memory layout adds the ``canary`` commands. Its layout
  and the commands are in the `internals <../../../doc/apps/rxbench-internals.md>`__.

See also
********

- `Receive bench internals <../../../doc/apps/rxbench-internals.md>`__: buffer sizing, SMP and the transmit memory layout.
- `Receive bench measurements <../../../doc/dev/rxbench-measurements.md>`__: the run behind the results.
- `Rate measurements <../../../doc/dev/rate-measurements.md>`__: the S31's Ethernet rates in context.
- `Bench tests <../../../doc/dev/testing-bench.md>`__: where this bench sits among the others.
- `Flash layout <../../../doc/dev/flash-layout.md>`__: the S31 partition table this image uses.

.. nav-start

Previous: `PTP chain internals <../../../doc/apps/ptp-chain-internals.md>`__ · Up: `Apps <../../../doc/apps/index.md>`__ · Next: `Receive bench internals <../../../doc/apps/rxbench-internals.md>`__

.. nav-end
