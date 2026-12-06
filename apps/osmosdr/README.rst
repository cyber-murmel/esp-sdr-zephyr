.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_osmosdr:

#######
osmosdr
#######

.. nav-start

Previous: `vrt_49_2 on the ESP32-S3 <../vrt_49_2/doc/s3.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `osmosdr reference <../../doc/apps/osmosdr/index.md>`__

.. nav-end

App type: radio interface (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

A USB SDR after HackRF's model, for osmosdr and GNU Radio hosts, on the XIAO ESP32S3.
Read it to use the board with gqrx or GNU Radio and to learn its rates and limits; you need a XIAO ESP32S3 and a USB cable.

Overview
********

Vendor control requests set the radio, bulk endpoints carry the samples, one direction at a time.
The protocol is in ``src/esdr_proto.h``, shared with the host tool ``tools/esdr_usb.c``. Its
requests are listed on the `Protocol <../../doc/apps/osmosdr/protocol.md>`__ page.
`osmosdr serial <doc/serial.rst>`__, `osmosdr on the ESP32-S31 <../osmosdr/doc/s31.rst>`__
and `osmosdr on the ESP32-P4 <../osmosdr/doc/p4.rst>`__ speak it too.

Receive
=======

- Gapless I/Q at 500, 250, 125, 62.5, 31.25 or 15.625 kS/s.
- 4, 8 or 16 bit items; 500 kS/s as 4 or 8-bit items only.
- USB full speed carries some 1.16 MB/s in (`M <../../doc/samples/transports.md>`__, `Host transports <../../doc/samples/transports.md>`__).
- The ring owns CPU 1 with that CPU's interrupts masked.
- USB, Wi-Fi and the shell run on CPU 0.
- `Gapless receive <../../doc/samples/rings.md>`__ describes the ring and its decimating filter.

Offset tuning
=============

It is on by default, and ``SET_OPTIONS`` switches it. The center is exact to the Hz, after the
crystal correction. `Tuning <../../doc/radio/tuning.md>`__ explains where the LO sits and how the
ring removes the offset.

Transmit
========

The host's samples go to the DAC stream. USB flow control paces the host about 50 ms ahead of
the air (not measured). `Transmit <../../doc/samples/transmit.md>`__ describes the DAC stream.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board target
     - Chip
     - Console
     - USB functions
   * - ``xiao_esp32s3/esp32s3/procpu``
     - ESP32-S3
     - CDC-ACM shell
     - the SDR's vendor interface, the console, DFU (MCUboot)

Build and flash
***************

.. code-block:: console

   west build --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/osmosdr
   west flash

- The app uses the same USB IDs as the other apps. Hosts find it by its vendor interface and the
  ``GET_INFO`` magic. `Build and flash <../../doc/apps/build-and-flash.md>`__ has the IDs and the host's udev rules.
- The first flash goes over USB-Serial-JTAG. Later updates use ``west dfu -s <usb serial>`` (see
  `Build and flash <../../doc/apps/build-and-flash.md>`__).
- The three ring banks leave little internal RAM, so the app places its buffers and stacks in
  high RAM (`osmosdr internals <../../doc/apps/osmosdr/internals.md#ram-placement>`__).

Usage
*****

Host tool
=========

.. code-block:: console

   cc -O2 -Iesp-sdr-zephyr/include \
      esp-sdr-zephyr/apps/osmosdr/tools/esdr_usb.c \
      -lusb-1.0 -lm -o esdr_usb
   ./esdr_usb -s <serial> info
   ./esdr_usb -s <serial> test-in        # USB throughput in; test-out for out
   ./esdr_usb -s <serial> rx -f 2450e6 -r 250e3 -g 32 -b 16 -t 10 -o rx.cs16
   ./esdr_usb -s <serial> tx -f 2450e6 -r 250e3 -G 4 -T 50e3 -a 0.3 -t 10
   ./esdr_usb -s <serial> trig -f 2440e6 -g 30 -R 8 -t 10 -o snaps.cs8   # a radio with
                                       # ESDR_MODE_TRIGGER: 80 MS/s around each burst

SoapySDR, GNU Radio, gqrx
=========================

``soapy/`` holds a SoapySDR module (``driver=esdr``) over the same protocol:

- receive and transmit, half duplex: activating one direction stops the other;
- CS8, CS16 and CF32;
- gains ``RF``, the receive index, and ``TX``, the power step;
- frequency correction in ppm.

gr-osmosdr reaches it through its ``soapy`` backend, which is how GNU Radio and gqrx use it.

.. code-block:: console

   cmake -S esp-sdr-zephyr/apps/osmosdr/soapy -B build-soapy && cmake --build build-soapy
   export SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy
   SoapySDRUtil --find="driver=esdr"
   gqrx        # device string: soapy=0,driver=esdr  (add ,serial=<serial> for one board)

``port=/dev/...`` in the device string selects the serial link instead, for the ESP32-C6's
`osmosdr serial <doc/serial.rst>`__ app.

In GNU Radio use ``osmosdr.source(args="numchan=1 soapy=0,driver=esdr")``. Use the same string
for ``osmosdr.sink(...)``. Ask for one of the receive rates, 500 kS/s down to 15.625 kS/s. Other
requests get the nearest one, which ``getSampleRate()`` reports. Changing a setting while
streaming restarts the device's stream: expect a few ms of zeros.

The Ethernet variants are described on these pages:

- `The ESP32-S31 over Ethernet: vrt=<address> <../../doc/apps/osmosdr/ethernet-receive.md>`__
- `Transmit over Ethernet: a transmit-only board <../../doc/apps/osmosdr/ethernet-transmit.md>`__
- `Half duplex over Ethernet: the vrt_49_2 board <../../doc/apps/osmosdr/ethernet-receive.md#half-duplex-over-ethernet-the-vrt_49_2-board>`__

gqrx
----

The development shell has gqrx and the module (``SOAPY_SDR_PLUGIN_PATH`` is set), nothing to build::

   nix-shell shell.nix --run gqrx

Elsewhere build the module (above) or ``nix-build -A soapy-esdr``, against the SoapySDR gqrx uses, and
set ``SOAPY_SDR_PLUGIN_PATH`` to its directory.

For an Ethernet board, give gqrx the ``vrt=<address>`` device string. The input rate, the
frequency range, the gain slider and what 20 and 40 MS/s ask of the host are in
`gqrx over Ethernet <../../doc/apps/osmosdr/ethernet-receive.md#gqrx-over-ethernet>`__.

Stream arguments
================

``getStreamArgsInfo()`` lists the receive stream arguments, which gr-soapy checks:

.. list-table::
   :header-rows: 1

   * - Argument
     - Effect
   * - ``bits=4``
     - 4-bit items on the wire
   * - ``trigger=<ratio>`` (``post=<samples>``)
     - triggered snapshots instead of a rate (see below)

``trigger`` needs a radio with the trigger mode: the WHY2025 badge's C6, directly or through its
bridge. The stream carries 80 MS/s snapshots of 16320 samples around each burst, one after
another, and the sample rate does not apply. `Snapshots <../../doc/samples/snapshots.md>`__
explains the triggered snapshots.

Spectrum viewer
===============

``tools/esdr_scope.py`` is a small standalone GNU Radio + PyQt5 app: one window, a frequency
spectrum above a waterfall, with on-screen frequency, sample rate, gain and ppm correction
controls. It talks to the board through the SoapySDR module above (build that first).

.. code-block:: console

   esp-sdr-zephyr/apps/osmosdr/tools/esdr_scope.sh --serial <serial> \
       --freq 2450e6 --rate 250e3 --gain 32 --corr -7.5

``esdr_scope.sh`` runs the script with GNU Radio's own Python, where PyQt5 and ``gnuradio.qtgui``
live, and the Qt platform plugin path. Both are found from the ``gnuradio-companion`` wrapper
nixpkgs builds, so the project's ``shell.nix`` needs no changes.

Output format
*************

Sample blocks
=============

Receive data comes in 4096-byte blocks on bulk IN: a 16-byte header, then interleaved I/Q. The
header holds:

- the magic ``EBLK``;
- flags;
- the sample count;
- the index of the first sample on the stream's time axis.

A jump in the index is a gap: the host did not read in time, or a retune restarted the ring.
The host fills it with zeros to keep the time axis.

Transmit data is plain interleaved I/Q on bulk OUT.

Changing a setting while streaming restarts the ring (a gap of about 4 ms for a retune, not measured) or the
transmit session.

Results
*******

All results but the last are from the XIAO ESP32S3. The setups and full figures are in
`osmosdr internals <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__.

- Receive at 250 kS/s, 16 bit and 8 bit, with fine tuning: 60 s, no gaps
  (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- Transmit at 250 kS/s from the host: 66 s, nothing dropped, no underruns
  (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- A tone from one board lands where expected on the other, to within their drift of about 100 Hz
  (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- Receive to transmit and back on one board: no errors
  (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- GNU Radio through the soapy backend: no gaps at 250 and 125 kS/s
  (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- Triggered snapshots in GNU Radio, with the WHY2025 badge's C6 as the trigger-mode radio and
  the Communicator sending bursts: 58 in 8 s, none lost
  (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).

Limitations
***********

- USB full speed caps receive at 500 kS/s with 8-bit items (1.0 MB/s, `D <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__; gapless in 5 s runs, `M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- Receive with 4-bit items at 500 kS/s is 0.5 MB/s, and a tone sits 1 dB lower over the floor than at 8 bit (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- Decimating by 32 leaves the filter 14.4 of its 15 cycles a pair (`M <../../doc/apps/osmosdr/internals.md#osmosdr-on-the-esp32-s3-setup-of-the-results>`__).
- Transmit interpolates linearly. Images at multiples of the sample rate are only attenuated by
  the interpolator's sinc squared response.
- Gains are uncalibrated PHY indices.
- The crystal error of several ppm needs ``SET_FREQ_CORR``. `Crystal calibration
  <../../doc/radio/crystal-calibration.md>`__ measures it against an LTE cell.
- No flash writes while streaming: the ring CPU runs with interrupts masked. DFU stops the
  stream first.

See also
********

- `osmosdr serial <doc/serial.rst>`__, `osmosdr on the ESP32-S31 <../osmosdr/doc/s31.rst>`__
  and `osmosdr on the ESP32-P4 <../osmosdr/doc/p4.rst>`__: the same protocol on other chips and
  links.
- `Gapless receive <../../doc/samples/rings.md>`__: the receive ring.
- `osmosdr internals <../../doc/apps/osmosdr/internals.md>`__: setups, RAM placement and details.

.. nav-start

Previous: `vrt_49_2 on the ESP32-S3 <../vrt_49_2/doc/s3.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `osmosdr reference <../../doc/apps/osmosdr/index.md>`__

.. nav-end
