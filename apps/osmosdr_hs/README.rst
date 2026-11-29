.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_osmosdr_hs:

##########
osmosdr_hs
##########

.. nav-start

Previous: `osmosdr_bridge <../osmosdr_bridge/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `vrt_49_2 reference <../../doc/apps/vrt_49_2/index.md>`__

.. nav-end

App type: radio interface (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

The ESP32-S31 as an osmosdr device over USB high speed: receive only, 8-bit items, up to
20 MS/s.

Overview
********

An ESP32-S31-Function-CoreBoard-1 or a VIEWE PLCM-UES31S043H800V480C-U acts as an
`osmosdr <../osmosdr/README.rst>`__ USB device on its USB 2.0 high-speed port, the radio on the
same chip.

- The host sees the same vendor interface as the S3's osmosdr app (VID 0x2fe3, PID 0x0005),
  with 512-byte bulk packets.
- The Soapy module and ``../osmosdr/tools/esdr_usb`` work unchanged.
- The samples come from the gapless ring through the modem's diagnostic bus
  (``esp_sdr_diag16.h``); `Gapless receive <../../doc/samples/rings.md>`__ describes the ring.

Copy or no copy
===============

By default ``batch_send()`` copies eight ring nodes (32 KiB) into one of three buffers per USB
transfer. ``CONFIG_APP_HS_ZEROCOPY=y`` (west build ``-- -DCONFIG_APP_HS_ZEROCOPY=y``) hands the ring's
own slab of eight nodes to USB instead: the ring's descriptors are re-pointed at one of three spare
slabs (``esp_sdr_diag16_slab_detach()``), and the transfer's completion gives the memory back. The RAM is
the same either way (the three spares move from the app into the library). A batch is dropped, with
the overflow flag, when no spare is free, as with three transfers out today; the library also drops it
when the DMA was too close to the slab to prove the swap in time (``slab_close`` and ``slab_stale`` in
the ``ring stopped`` log). Checking an image: the samples of a held transfer cannot be told from a
DMA overwrite by the block headers (the DMA never writes the hole), so a stream check needs a
known signal (a tone, checked on the host for steps and repeats).

Measured on the CoreBoard at 20 MS/s (HS port alone on its hub): 86 % of the CPU free against 80 % with
the copy. Four runs of 300 s dropped no batch or one (the moment all three spares were out); none was
refused as too close or stale. No repeated non-zero node in captures with forced gaps.

Rates and formats
=================

- Receive only, 8-bit items.
- 20, 16, 10, 8, 5, 4, 3.2, 2.5 or 2 MS/s: 160 MHz over an even divider.
- A host that asks ``ESDR_REQ_GET_RATES`` (``esdr_proto.h``; the SoapySDR module and
  ``esdr_usb`` do) gets them all; an older one knows 20, 10 and 5.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board target
     - Board
     - High-speed port
     - Console and flashing
   * - ``esp32s31_function_coreboard/esp32s31/hpcore``
     - ESP32-S31-Function-CoreBoard-1
     - USB-A socket J4
     - the UART bridge on a USB-C port (CP2102N)
   * - ``ues31s043h800v480c_u/esp32s31/hpcore``
     - VIEWE PLCM-UES31S043H800V480C-U
     - its USB-A socket, the OTG port
     - the USB-C socket (CH340)

Connecting it
=============

VBUS on J4
----------

**The HS port is the board's USB-A socket J4, and its VBUS is always driven** (a TPS2051C with
its enable pulled high, no GPIO).

- A plain A-to-A cable ties the board's 5 V to the host's.
- Use one with VBUS cut, or tape over pin 1 of the plug, from J4 to a USB-A port of the host, and
  power the board from one of its USB-C ports.
- An A-to-C cable into a host's USB-C port cannot work: the cable makes the host the sink.
- An A-to-C cable with VBUS cut and a C-to-A adapter on its C end does work.

The cable
---------

**The cable decides whether this is high speed at all.** Cut only VBUS and leave the data pair
twisted and whole.

- A first cable, with its data pair not kept that way, passed the chirp and worked at
  12 Mbit/s.
- At 480 Mbit/s the host saw ``device descriptor read/64, error -71``: the chip's receiver
  decoded not one start-of-frame packet at its boot squelch setting, and lost most packets at
  any lower one.
- With a proper cable the same image enumerates first time.
- A USB stick plugged straight into J4, with the controller in host mode, showed the chip's own
  path clean: 620 of 620 descriptor reads over 13 of the 16 squelch settings, the boot value
  among them.

Other ports and pads
--------------------

The USB-C ports stay usable: the UART bridge has esptool and the log, USB-Serial-JTAG stays up
for OpenOCD.

**GPIO 20 to 25, 36 to 40, 42 to 44, 47 and 48 are driven at up to 40 MHz: nothing may be
connected to them on J2.**

VIEWE board
===========

``ues31s043h800v480c_u/esp32s31/hpcore`` runs this app too and connects the same way: its
USB-A socket is the OTG port, its VBUS is always driven, power and console are on the USB-C
socket. There the ring's 16 pads are the panel's data lines, GPIO 2 to 17, so this image leaves
the display dark.

Building and flashing
*********************

.. code-block:: console

   west blobs fetch hal_espressif
   west blobs fetch esp-sdr-zephyr
   west build -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/osmosdr_hs
   west flash --esp-device /dev/serial/by-id/usb-Silicon_Labs_CP2102N_*

The VIEWE board builds as ``ues31s043h800v480c_u/esp32s31/hpcore`` and flashes through its
CH340, ``/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0``.

The image boots through MCUboot (sysbuild, ``Kconfig.sysbuild``, ``sysbuild.cmake``): ``west flash`` writes MCUboot at
0x2000 and the signed image into slot 0 at 0x20000 (the release's ``merged.bin`` holds both, to write at 0x0). The
flash layout and MCUboot's trimmed configuration are ``apps/multiapp``'s (``boards/`` includes the layout too):
Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519. The image is signed with MCUboot's public
development key (``root-ed25519.pem`` in its tree) unless ``-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>`` names another.
In that layout the storage partition, with the crystal correction's settings, is at 0x7b0000. On v0.4.0-rc1 it was at
0xfb0000: a crystal calibration made then is not found, so calibrate again (there is no migration). The image has no
software reset (no ``CONFIG_REBOOT``, no shell, no watchdog), so nothing has to stop the ring's DMA before a CPU
reset, which does not reset it and which MCUboot's second stage, loaded into TCM groups 1 to 3, would meet in group 2. A fatal error halts; the
reset button (and the UART bridge's RTS) pulls the chip's enable pin, which resets everything.

What the stream leaves of the CPU, without USB (``selftest.conf``) and in the log with it
(``loadlog.conf``; under sysbuild the options carry the image's name):

.. code-block:: console

   west build -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/osmosdr_hs \
     -- -Dosmosdr_hs_EXTRA_CONF_FILE=selftest.conf
   west build -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/osmosdr_hs \
     -- -Dosmosdr_hs_EXTRA_CONF_FILE=loadlog.conf

`Apps <../../doc/apps/index.md>`__ has the steps all apps share.

Usage
*****

Stream behaviour
================

Overflow
--------

The ring never waits. A host that falls behind gets whole blocks or none, with
``ESDR_BLK_OVERFLOW`` on the next one and the block index jumping over what went.

Restarts
--------

- At a fixed gain each start runs the DC servo on the ring, which takes some 500 ms.
- So does every change of frequency, gain, rate or bandwidth: the stream stops and comes back.
- The block index counts the samples the restart lost, so it stays the time axis.
- A request repeating the value in force changes nothing and restarts nothing.

Gaps in the hosts
-----------------

.. list-table::
   :header-rows: 1

   * - Host
     - Fills a gap with zeros up to
     - A longer gap
   * - The Soapy module
     - 1,000,000 samples (50 ms at 20 MS/s)
     - reported with ``SOAPY_SDR_END_BURST`` and in its log
   * - ``esdr_usb``
     - 100,000,000 samples
     - counted

Automatic gain
--------------

Automatic gain has no servo, the gain moves: its DC stays where the PHY's tables leave it, some
2 steps on a quiet band at an rms of 2.5. `Gain <../../doc/radio/gain.md>`__ describes the AGC.

Tuning range
------------

A frequency outside the PLL's reach, 2200 to some 2900 MHz, gives no stream: ``GET_STATE`` says
center 0 and the stats keep the error. `Tuning <../../doc/radio/tuning.md>`__ has the ranges of
each chip.

Measurements
************

Throughput
==========

Measured on one board against a host's xHCI port:

.. list-table::
   :header-rows: 1

   * - Run
     - Through
     - Result
   * - 20 MS/s for 300 s
     - ``esdr_usb``
     - 40.157 MB/s on the wire, block headers included: no gap, no overflow, no bad block
   * - 20 MS/s for 35 s
     - SoapySDR's rate test
     - no gap
   * - every rate of the list for 5 s
     - ``esdr_usb``
     - 100 % of the rate, no gap, no overflow
   * - 16, 3.2 MS/s and 7 MS/s (taken as 8) for 8 s
     - SoapySDR's rate test
     - no gap, nothing dropped

On the VIEWE board, with the same VBUS-cut cable: 20 MS/s for 30 s, 40.157 MB/s, no gap,
overflow or bad block.

CPU load
========

CPU left free by the stream:

.. list-table::
   :header-rows: 1

   * - Rate
     - With USB (``loadlog.conf``)
     - Without USB (``selftest.conf``)
   * - 40 MS/s
     -
     - 72 %
   * - 20 MS/s
     - 81 %
     - 86 %
   * - 10 MS/s
     - 87 %
     -
   * - 5 MS/s
     - 96 %
     -

Host stalls
===========

A host process stopped for 40 ms loses nothing: what the host has queued (32 transfers of
64 KiB, in ``esdr_usb`` and the Soapy module) and what the device holds cover it. Longer stalls
lose their excess in whole batches, flagged, the host and the device agreeing on the count.

Limitations
***********

- There is no digital filter: a lower rate takes every n-th sample of the bus, and the analog
  low-pass goes no lower than some 13 MHz, so the rates below 20 MS/s alias.
- Streaming needs a high-speed link: at full speed ``ESDR_MODE_RX`` is refused with a stall.
- A suspend stops the stream and the pads. The port's VBUS is the board's own, so a suspend is
  all a pulled cable leaves.
- A host that resumes with no bus reset gets its stream back at index 0 with ``ESDR_BLK_GAP``;
  a bus reset ends the stream. This is read from the code, not yet run with a real suspend.

See also
********

- `pcap <../pcap/README.rst>`__: every Bluetooth LE and 802.15.4 channel of this stream at once,
  decoded into pcapng for Wireshark by ``tools/esdr_gr_pcap.py`` (GNU Radio on the host; its
  section "Every channel of a wideband stream").
- `osmosdr <../osmosdr/README.rst>`__: the protocol, the host tool and the Soapy module.
- `Gapless receive <../../doc/samples/rings.md>`__: the diagnostic-bus ring.
- `Host transports <../../doc/samples/transports.md>`__: the high-speed USB controller and its
  FIFOs.

.. nav-start

Previous: `osmosdr_bridge <../osmosdr_bridge/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `vrt_49_2 reference <../../doc/apps/vrt_49_2/index.md>`__

.. nav-end
