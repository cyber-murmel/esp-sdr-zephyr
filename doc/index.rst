.. SPDX-License-Identifier: GPL-3.0-or-later

##############
zsdr
##############

Zephyr Software Defined Radios

A Zephyr module that turns the Wi-Fi radio of five ESP32 chips into a software defined radio: raw
I/Q receive, and transmit on all but the ESP32. It also holds an IEEE 802.15.4 software radio, a
Zigbee coordinator and the apps that use them.

Start here
**********

.. list-table::
   :header-rows: 1
   :widths: 15 40 45

   * - Reader
     - Page
     - You get
   * - SDR user
     - `Zephyr Software Defined Radios <../README.rst>`__
     - Safety, flashing, best rate per board
   * - SDR user
     - `The radio <radio/index.md>`__
     - Chips, tuning range, gain
   * - SDR user
     - `Apps <apps/index.md>`__
     - What each app does and where it runs
   * - Developer
     - `Reference <dev/index.md>`__
     - Chip notes, tests, bench logs, registers
   * - Developer
     - `Writing the docs <dev/writing.md>`__
     - Page kinds, rules and how to build the site

.. figure:: radio/tuning-range.svg
   :alt: Bar chart of the LO range on air per chip: ESP32-S3 1817 to 2793 MHz, ESP32-C6 1774 to at least 2856 MHz, ESP32-C5 2140 to 2716 and 4734 to 5900 MHz, ESP32-S31 2200 to about 2900 MHz, ESP32 not measured
   :width: 100%

   Every chip with a known range covers 2.4 GHz; only the ESP32-C5 reaches 5.8 GHz (4734 to 5900 MHz).
   Ranges and sources: `Tuning <radio/tuning.md>`__.

The parts
*********

Five parts, each building on the one before:

#. `The radio <radio/index.md>`__: the receive and transmit paths, tuning, gain and filters.
#. `Samples in and out <samples/index.md>`__: snapshots, gapless receive, transmit and host transports.
#. `Modulation and coding <modem/index.md>`__: the channelizer, IEEE 802.15.4, GFSK, QAM and OFDM.
#. `Apps <apps/index.md>`__: the apps, their internals and the MCH2022 badge.
#. `Reference <dev/index.md>`__: chip notes, testing, bench logs, roadmaps, designs and register pages.

The docs assume C, Zephyr (west, Kconfig, devicetree) and basic signal processing. Bench
measurements back the claims. The Zigbee stack's API is documented by its headers in
``include/zigbee/``. This project is not for productive use; see Safety in `Zephyr Software Defined Radios <../README.rst>`__.

API reference
*************

The API reference of the library is generated with Doxygen from ``include/``:
`API reference`__. The library's groups follow the order of the parts; the IEEE 802.15.4 groups
come after them.

__ doxygen/index.html

Contents
********

.. toctree::
   :maxdepth: 2
   :caption: Contents

   overview
   overview-dependencies
   radio/index
   samples/index
   modem/index
   apps/index
   dev/index
   glossary

Indices
*******

* :ref:`genindex`
* :ref:`search`
