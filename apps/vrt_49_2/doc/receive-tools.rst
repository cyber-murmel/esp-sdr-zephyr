.. SPDX-License-Identifier: GPL-3.0-or-later

######################################################
The receive path of apps/vrt_49_2: host tool and tests
######################################################

.. nav-start

Previous: `The transmit path of apps/vrt_49_2 (former txstream_eth) <transmit.rst>`__ · Up: `vrt_49_2 reference <../../../doc/apps/vrt_49_2/index.md>`__ · Next: `Receive at 80 MS/s, 4+4 bit items <../../../doc/apps/vrt_49_2/receive-80.md>`__

.. nav-end

The host tool ``vrt_udp``, how to build the tools, and the tests of the receive path. Read it to capture the stream on a
host or to see what was verified on the board. It is part of `the receive path <receive.rst>`__.

Host tool
*********

``tools/vrt_udp.c`` (gcc and libvrt's sources, no root)::

   vrt_udp <board address or name> [-r samples/s] [-f Hz] [-g gain|auto] [-t seconds] [-o file|-] [-b MiB] [-p port] [-T] [-q]

IPv6 first (AAAA and link-local before A; the family used is printed). Subscribes with the cookie, renews each second, sends the settings until the board acknowledges (five tries), writes interleaved int8 I,Q to the file or ``-o -`` for stdout,
fills gaps with zeros so time stays unbroken (up to 5 s of gap), prints per second status on
stderr and exits non-zero on any loss: counter gaps (network), samples the board flagged or a restart of the
time axis, kernel drops (``SO_RXQ_OVFL``, counted from 0 and separate), write errors, writer overflow, bad
packets, a board silent for 5 s, a capture shorter than -t, settings never acknowledged (4), another host
holding the stream (3, ``-T`` takes over), no stream (5). It ends in 5 s of SIGTERM or SIGINT whatever
the disk or the pipe does. One receive thread (``recvmmsg``, the
largest ``SO_RCVBUF`` the system grants) and one writer thread with a ring.

``-z`` asks for IPv6 packets with a zero UDP checksum (it sets ``UDP_NO_CHECK6_RX`` and the flag byte
after the cookie); the board does it only if built with ``CONFIG_APP_VRT_V6_ZERO_CSUM`` and
answers with the packets as before otherwise (the socket then drops them: do not use -z against a
board without it).

``tools/vrt_udp.py`` is the fallback for a few MS/s (no settings). ``tools/vrt_fake.c`` and
``tools/loopback_test.sh`` test the tool on 127.0.0.1 against a fake board.

Build the tools::

   L=modules/lib/libvrt; T=esp-sdr-zephyr/apps/vrt_49_2/tools
   nix-shell -p gcc --run "gcc -O2 -Wall -pthread -o build-clanker/host/vrt_udp $T/vrt_udp.c -I$L/include -I$L/src $L/src/vrt_*.c $L/src/timestamp_to_calendar.c"

At 80 MB/s raise ``net.core.rmem_max`` (``sysctl``, root) or the kernel drops datagrams; vrt_udp
tells the buffer it got and counts the drops.

Tests
*****

``tests/unit/vrt_eth``: packet bytes against libvrt, timestamps past 2^32 samples, count and loss
flags through the cells, the MTU split, IPv4 and IPv6 headers and checksums. Run with
``scripts/run-unit-tests.sh``.

On the board (2026-11-25): link, DHCP, the net_context datagram path, the cookie handshake, 20 and 40
MS/s over IPv4 and IPv6, SMP. Not verified there: a second host on the same IP (MAC), a lost
tune, the poll-demand and underflow interrupt path (TX_FAST), RAM function placement, a DHCP lease
change while streaming, the one-core build, an hour-long run. Zero-copy
from the ring (diag16 slab detach) is not used.

See also
********

- `Receive path <receive.rst>`__: the packets and the handshake the tool speaks.
- `Transmit path <transmit.rst>`__: ``vrt_tx``, the transmit counterpart.
- `App README <../README.rst>`__: build and images; the figures are in the `measurements <../../../doc/apps/vrt_49_2/measurements.md>`__.
- `GNU Radio examples <../gnuradio/README.rst>`__: GNU Radio flowgraphs and the ``vrt_source`` block, some fed by ``vrt_udp`` through a pipe.

.. nav-start

Previous: `The transmit path of apps/vrt_49_2 (former txstream_eth) <transmit.rst>`__ · Up: `vrt_49_2 reference <../../../doc/apps/vrt_49_2/index.md>`__ · Next: `Receive at 80 MS/s, 4+4 bit items <../../../doc/apps/vrt_49_2/receive-80.md>`__

.. nav-end
