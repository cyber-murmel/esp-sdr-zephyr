ESP-SDR half duplex VITA 49.2 over Ethernet
###########################################

.. nav-start

Previous: `tx_tone <../../samples/tx_tone/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `vrt_49_2 on the ESP32-S3 <doc/s3.rst>`__

.. nav-end

One VITA 49.2 radio on the gigabit Ethernet of the ESP32-S31-Function-CoreBoard-1.
It receives gapless I/Q at up to 40 MS/s (80 MS/s on the SMP image) and transmits 20 or 40 MS/s from a host.
Read it to use the board with GNU Radio, gqrx or the host tools.

App type: radio interface (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

Overview
********

The app does one job at a time, in one image, on one UDP port (4992) with one subscriber.
It replaces the receive-only ``stream_eth`` and the transmit-only ``txstream_eth``.
The XIAO ESP32S3 variant also streams VITA 49.2, over USB: see `vrt_49_2 on the ESP32-S3 <doc/s3.rst>`__.
`The history <../../doc/apps/vrt_49_2/internals.md#history-what-came-from-where>`__ says where each part of them went.

- Receive mode: gapless I/Q from the ring to the host, at 20 or 40 MS/s with 8 bit items.
  At 80 MS/s it sends 4+4 bit items; that rate needs the default (SMP) image.
- Transmit mode: the host streams samples and the DAC plays them, at 20 or 40 MS/s.
- The board starts in the receive mode when a host subscribes.
  A transmit request from the subscriber stops the receive mode and starts the transmit run.
- When the run ends, the board returns to the receive mode by itself while the subscription lasts.

A second host gets "busy" while the first is subscribed, in both modes.
A deliberate takeover replaces the subscriber.
`The control port <../../doc/apps/vrt_49_2/internals.md#the-control-port-two-modes-one-subscriber>`__ lists every message and rule.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board target
     - Chip
     - Link
     - Console
   * - ``esp32s31_function_coreboard/esp32s31/hpcore``
     - ESP32-S31
     - gigabit Ethernet
     - UART shell

Build and flash
***************

Run this from the workspace root:

.. code-block:: console

    west build -p -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/vrt_49_2
    west flash

The image boots through MCUboot and is signed with MCUboot's public development key.
Any image signed with that key is accepted by this bootloader.
The app has no update path of its own: flash a new image again, and ``west dfu`` does not apply.
`The internals <../../doc/apps/vrt_49_2/internals.md#mcuboot-and-the-reset-path>`__ give the flash layout, the reset path and the image sizes.

Pass ``-- -Dvrt_49_2_EXTRA_CONF_FILE=<file>`` to build a variant:

``onecore.conf``
    One core, receive only.
    A transmit request is refused with code 8, and 80 MS/s is not offered.

``product.conf``
    No statistics, no net shell, no kernel shell.

``injector.conf``
    The transmit mode's injector (``tx tone``, ``tx inject``) makes packets on the board, for a bench without a host.
    A transmit request from a host is refused.

`The variants <../../doc/apps/vrt_49_2/internals.md#build-variants>`__ list what each one changes.
The link runs a check that fails the build when the memory layout breaks its rules.

Usage
*****

Receive
=======

Start a receiver on the host, with the board's address:

- ``vrt_udp`` is the plain C receiver: it renews the subscription, fills gaps with zeros and counts losses.
- The GNU Radio source and flowgraphs in ``gnuradio/`` (``vrt_pipe.py`` up to 40 MS/s, ``vrt_source.py`` up to about 10 MS/s).
- The SoapySDR module of the `osmosdr <../osmosdr/README.rst>`__ app drives this image as one device.
  gqrx and GNU Radio use it with the device string ``driver=esdr,vrt=<address>``.

For example, a 10 s capture at 40 MS/s into a file:

.. code-block:: console

    vrt_udp <board address> -r 40e6 -f 2.44e9 -g auto -t 10 -o iq.cs8


`Receive tools <doc/receive-tools.rst>`__ explains the options and the build.
`Receive <doc/receive.rst>`__ describes the stream, the settings and the rates.

Transmit
========

``vrt_tx`` sends the samples, paced by the board's credits.
With ``--source board`` it plays the board's own tone, and ``--verify`` reads the bank back.
The carrier is set on the UART with ``tx init <MHz>``, because the network has no frequency of its own.
RF stays off unless ``vrt_tx --rf`` is armed on the board with ``tx arm``.

.. code-block:: console

    vrt_tx --to <board address> --rate 20 --fmt iq8 --source board --verify --seconds 20

`Transmit <doc/transmit.rst>`__ describes the stream, the arming and the limits.

Switching modes
===============

One subscription covers both modes.
A host that subscribes receives; ``vrt_tx`` subscribes, ignores the data until its request stops them, and then transmits.
When the run ends, the receive stream comes back on the same subscription.
``tools/hdx_cycle.py`` tests this cycle on one socket.

Receive at 80 MS/s, 4+4 bit items
*********************************

This section is on the page `Receive at 80 MS/s, 4+4 bit items <../../doc/apps/vrt_49_2/receive-80.md>`__.

Shell on the UART
*****************

This section is on the page `Shell on the UART <../../doc/apps/vrt_49_2/shell.md>`__.

Output format
*************

The board sends VITA 49.2 data packets of I/Q items, with context packets for the settings.
Replies and statuses use the cookie protocol on the same port.
`Receive <doc/receive.rst>`__ lists the packet layout.
The wire of the transmit mode is on the `txs <../../doc/dev/txs.md>`__ page.

Results
*******

Headline numbers from a bench run with RF off.
Each row links to its entry in the `measurements <../../doc/apps/vrt_49_2/measurements.md>`__ log.
Times are in ms, losses in packets.

.. list-table::
   :header-rows: 1

   * - Case
     - Result
     - Grade
   * - `Receive 20 MS/s, 30 s <../../doc/apps/vrt_49_2/measurements.md#receive-alone>`__
     - 0 packets lost, 0 dropped
     - M
   * - `Receive 40 MS/s, 30 s <../../doc/apps/vrt_49_2/measurements.md#receive-alone>`__
     - 0 packets lost
     - M
   * - `Transmit 20 MS/s, 20 s runs <../../doc/apps/vrt_49_2/measurements.md#transmit>`__
     - 3 of 5 clean, 2 with 2 underruns
     - M
   * - `Switch to the transmit mode <../../doc/apps/vrt_49_2/measurements.md#switch-times>`__
     - 4.6 to 5.7 ms to the engine playing
     - M
   * - `One socket receive, transmit, receive <../../doc/apps/vrt_49_2/measurements.md#one-socket>`__
     - 346 to 377 ms after TXGO, including a transmit run of about 330 ms
     - M
   * - `Transmit with RF on <../../doc/apps/vrt_49_2/measurements.md#not-measured-yet>`__
     - not tested with this image
     - not measured

See `the measurements <../../doc/apps/vrt_49_2/measurements.md>`__ for the setups, counts and the other cases.
`Host transports <../../doc/samples/transports.md>`__ and the `radio comparison <../../doc/radio/comparison.md>`__ put this link next to the others.

Limitations
***********

- Half duplex: one mode runs at a time, for one subscriber.
- 80 MS/s needs the SMP image; the one core image refuses it.
- The one core image does not transmit.
- The board has no update path of its own.
- A hardware or watchdog reset runs no software and can still hit a running DMA.

Not here yet
============

No transmit run with RF on was made with this image.
So the radio chain after an RF run, and the retune of the next receive start, are known by reading the code only.

See also
********

- `Receive <doc/receive.rst>`__, `transmit <doc/transmit.rst>`__ and `receive tools <doc/receive-tools.rst>`__: the stream, the transmit mode and the host tools.
- `GNU Radio source <gnuradio/README.rst>`__: the source block and its self tests.
- `vrt_49_2 reference <../../doc/apps/vrt_49_2/index.md>`__: internals, measurements, 80 MS/s and the shell.
- `osmosdr <../osmosdr/README.rst>`__: the USB radio, and the Soapy module for this image.

.. nav-start

Previous: `tx_tone <../../samples/tx_tone/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `vrt_49_2 on the ESP32-S3 <doc/s3.rst>`__

.. nav-end
