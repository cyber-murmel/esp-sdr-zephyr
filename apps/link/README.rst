.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_link:

####
link
####

.. nav-start

Previous: `usb_bulk_iq <../../samples/usb_bulk_iq/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `wpan <../../tests/bench/wpan/README.rst>`__

.. nav-end

App type: standalone (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

A packet radio link between two ESP32-S3 boards, on the raw Wi-Fi I/Q paths of the ``esp-sdr``
module at the native 80 MS/s. It has an iperf style throughput test on the USB shell.
Read it to run the link and know its rates; you need two ESP32-S3 boards.

Overview
********

How the PHYs work is in `QAM and OFDM <../../doc/modem/qam-ofdm.md>`__, the codes in
`Error correction <../../doc/modem/fec.md>`__.

.. term-ok

- **PHY** (``src/qam.c``): single carrier QPSK to 4096-QAM; frames are built cyclic and played in
  a DAC loop.
- **Error correction** per frame: ``RS(255,223)``, extended Hamming ``(128,120)``, binary BCH
  codes from ``src/bch.c``, or none.
- **Pairs**: two half length frames looped together, decoded on both CPUs and answered with one
  ACK.
- **MAC** (``src/mac.c``): CSMA/CA with stop and wait ARQ.
- **OFDM**: a second PHY, ``src/ofdm.c``, with its link frames in ``src/ofdm_frame.c``. The MAC
  uses them instead of QAM.

Hardware
********

Two XIAO ESP32S3 boards, one sending and one receiving.

Build and flash
***************

Build with sysbuild (MCUboot, USB DFU) and flash each board once:

.. code-block:: console

   west build --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/link
   west flash

Later updates go over USB DFU with ``west dfu -d <build dir> [-s <usb serial>]``
(`Build and flash <../../doc/apps/build-and-flash.md>`__, "DFU updates").

Usage
*****

Host tools and simulators
=========================

QAM over the MAC
----------------

``tools/link_perf.py`` drives both boards at once:

.. code-block:: console

   tools/link_perf.py run --server <serial> --client <serial> -t 10 -m 256qam \
           -f rs -w 2 --set txgain=4 --set rxgain=32     # --dst 0xff: broadcast, no ACKs

``tools/link_perf.py dump`` saves a capture for ``tools/qam_sim.c``, the host simulator of the PHY
(see its header for the build line).

OFDM over the MAC
-----------------

Both boards set alike:

.. code-block:: console

   tools/link_perf.py run --server <serial> --client <serial> -t 20 -m 64qam \
           --set phy=1 --set txgain=4 --set rxgain=32 --set ackair=200

The raw OFDM PHY test from the host:

.. code-block:: console

   tools/link_perf.py ofdm --rx <serial> --tx <serial> -n 100 \
           --set txgain=4 --set rxgain=32 --set bw=30 --set ch=96

``tools/ofdm_sim.c`` is the OFDM host simulator. It simulates the PHY, and with ``FRAME=1`` the
link frames, with ``ACK=1`` the ACKs, with ``SPLIT=1`` the two-CPU split. It also decodes a
capture saved with ``dump``.

Shell
=====

The shell is on ``/dev/serial/by-id/usb-Zephyr_Project_ESP-SDR_Link_*``.

Link commands
-------------

.. code-block:: console

   link status                       # address, settings, counters, timing
   link set txgain 4 rxgain 32       # several at once; also bw, cbw, amp, air, turn, ...
   link server                       # on the receiving board
   link client 0x00 -t 10 -m 256qam -f rs -w 2

- ``-m`` picks the modulation, ``-w 2`` pairs and ``-w 1`` single frames.
- ``-f <code>`` picks the error correction (`Error correction <../../doc/modem/fec.md>`__).
- The codes are ``rs``, ``none`` or ``bch<t>-<bytes>``.
- ``link set phy 1`` on both boards (and the same ``ofdm set`` settings on both) makes the MAC use
  the OFDM PHY.

OFDM commands
-------------

``ofdm set`` changes the layout, several keys at once. The keys are:

.. list-table::

   * - ``bw``
     - ``ch``
     - ``cp``
   * - ``fs``
     - ``rxdiv``
     - ``pilots``
   * - ``smooth``
     - ``amp``
     - ``syms``
   * - ``mod`` (for the raw test)
     -
     -

The raw PHY test outside the MAC, with known test bits:

.. code-block:: console

   ofdm set bw 26 ch 84 mod 64qam
   ofdm tx -t 10                     # on the sending board
   ofdm rx -n 100 -v                 # on the receiving one; -v: channel per subcarrier,
                                     # -d: dump the first capture with errors
   ofdm bench                        # FFT and RS decode times

The streaming test, frames played back to back without leaving TX:

.. code-block:: console

   ofdm set bw 26 ch 84 mod 16qam    # on both
   ofdm stx -t 5 -p 6000             # sending board: a frame every 6000 us
   ofdm srx -t 6                     # receiving board

What ``ofdm snr`` and these tests measure is in `QAM and OFDM <../../doc/modem/qam-ofdm.md>`__.

Results
*******

Throughput over the MAC, from the bench logs linked in
`QAM and OFDM <../../doc/modem/qam-ofdm.md>`__:

.. list-table::
   :header-rows: 1

   * - PHY
     - Throughput
     - Conditions
     - Grade
   * - QAM
     - up to 1.69 Mbit/s
     - 256-QAM, RS, pairs; bound by the receiver's decode time
     - `M <../../doc/dev/qam-ofdm-measurements.md#qam-link>`__
   * - OFDM
     - up to 5.5 Mbit/s
     - OFDM over the MAC with ACKs, after the sender's rework
     - `M <../../doc/dev/qam-ofdm-measurements.md#sender-build>`__

- Before the sender's rework OFDM over the MAC reached 2.24 Mbit/s (30 MHz, 96 subcarriers,
  64-QAM; `M <../../doc/dev/qam-ofdm-measurements.md#ofdm-over-the-mac>`__).
- 26 MHz is the default bandwidth.

Limitations
***********

- Wide frames need two settings, both the defaults: the 40 MHz mode (``cbw 2``) and ``amp`` 90 or
  less. See `Filters <../../doc/radio/filters.md>`__.
- The forced receive gain is lost now and then and the library re-forces it (``link status``,
  engine line): see `Gain <../../doc/radio/gain.md>`__.

See also
********

- `QAM and OFDM <../../doc/modem/qam-ofdm.md>`__: the PHYs, the MAC, the measurements.
- `Error correction <../../doc/modem/fec.md>`__: RS, Hamming and BCH codes.
- `Build and flash <../../doc/apps/build-and-flash.md>`__: DFU updates and USB access.

.. nav-start

Previous: `usb_bulk_iq <../../samples/usb_bulk_iq/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `wpan <../../tests/bench/wpan/README.rst>`__

.. nav-end
