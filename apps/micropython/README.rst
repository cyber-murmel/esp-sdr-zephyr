.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_micropython:

###########
micropython
###########

.. nav-start

Previous: `multiapp internals: other chips, bugs, Zephyr changes and risks <../../doc/apps/multiapp-internals-chips-bugs.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `micropython reference <../../doc/apps/micropython/index.md>`__

.. nav-end

App type: standalone (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

MicroPython with a GNU Radio stand-in that runs GRC exports unmodified, on ESP32-S3, ESP32-C5,
ESP32-P4, ESP32 and ESP32-S31 boards.

Overview
********

MicroPython (its Zephyr port, built by MicroPython's Zephyr module) is the main program of the
XIAO ESP32S3, with a ``gnuradio`` stand-in that runs flowgraphs exported from GNU Radio
Companion unmodified.

- Copy the ``.py`` file GRC writes to the board and run it, or start it from the launcher's
  menu as an app (`Launcher and apps <../../doc/apps/micropython/launcher.md>`__).
- The same app builds headless for the ESP32-C5-Zero, the bench's coordinator, which also
  drives the bench's RF switch (`ESP32-C5 bench coordinator <../../doc/apps/micropython/boards-c5-badges.md>`__).
- It also runs on the Hackaday Communicator (`Hackaday Communicator`_), the WHY2025 and MCH2022
  badges and the VIEWE ESP32-S31 board (`Boards`_).

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board target
     - Chip
     - REPL
     - Section
   * - ``xiao_esp32s3/esp32s3/procpu``
     - ESP32-S3
     - CDC-ACM
     - `XIAO ESP32S3`_
   * - ``communicator_badge/esp32s3/procpu``
     - ESP32-S3
     - CDC-ACM
     - `Hackaday Communicator`_
   * - ``waveshare_esp32c5_zero/esp32c5/hpcore``
     - ESP32-C5
     - USB-Serial-JTAG
     - `ESP32-C5 bench coordinator <../../doc/apps/micropython/boards-c5-badges.md>`__
   * - ``why2025_badge/esp32p4/hpcore``
     - ESP32-P4, the radio on the badge's ESP32-C6
     - CDC-ACM on USB-C port J8
     - `WHY2025 badge <../../doc/apps/micropython/boards-c5-badges.md>`__
   * - ``mch2022/esp32/procpu``
     - ESP32
     - the console UART, through the badge's RP2040
     - `MCH2022 badge <../../doc/apps/micropython/boards-c5-badges.md>`__
   * - ``ues31s043h800v480c_u/esp32s31/hpcore``
     - ESP32-S31
     - the console UART, on the USB-C socket's CH340
     - `VIEWE ESP32-S31 <../../doc/apps/micropython/boards-s31.md>`__

XIAO ESP32S3
============

Wired as in `mp-lvgl-example <https://github.com/cyber-murmel/mp-lvgl-example>`__:

.. list-table::
   :header-rows: 1

   * - Part
     - Pins
   * - ST7789V 320x240 display and SD card
     - SPI2: SCK D8, MISO D9, MOSI D10
   * - Display
     - CS D2, D/C D1, reset D0
   * - SD card
     - CS D7; it runs at 12 MHz, since the pins reach SPI2 through the GPIO matrix
   * - Rotary encoder
     - D3/D4, its switch on D5

Hackaday Communicator
=====================

On the Hackaday Communicator badge (``communicator_badge/esp32s3/procpu``) the app uses the
board's own hardware (Zephyr's board documentation):

- The 428x142 NV3007 display. The launcher and the GUI lay out for its size
  (``esdr.display_size()``); what does not fit below the header scrolls into view when it takes
  the focus.
- The keyboard in place of the knob: up and down move the focus, left and right change values,
  Enter selects, Esc goes back, Esc held 1.5 s returns to the launcher.
- No SD card: only ``/FLASH:`` (``esdr.sd_info()`` raises ENODEV).
- The display SPI runs without GDMA, and UART0, the SAO bus and the LoRa module are off, for the
  image to end below the ring banks.

Building and flashing
*********************

.. code-block:: console

   west build --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/micropython
   west dfu

``west dfu`` finds the REPL on the CDC-ACM port and runs the MCUboot shell's commands through
``esdr.shell()``: it interrupts the running app (Ctrl-C), checks the new image and confirms it,
then restarts the launcher (Ctrl-D). By hand, or after ``west dfu --no-confirm``::

   >>> import esdr; esdr.shell("mcuboot confirm")

Without DFU access, hand the USB port to the USB-Serial-JTAG from the REPL
(``esdr.shell("usj")``) and write the image with ``esptool``; ``west dfu --esptool`` does all of
it. `Apps <../../doc/apps/index.md>`__ has the recovery steps and the DFU updates all
apps share.

``tools/check_capture.py`` checks a recording on the host (length, level, DC, strongest line).

The other boards build as their sections under `Boards`_ show.

Usage
*****

Storage and USB
===============

Volumes
-------

.. list-table::
   :header-rows: 1

   * - Volume
     - What it is
   * - ``/FLASH:``
     - a 4 MB FAT volume in the upper half of the flash, formatted on first use. It holds the
       scripts and apps (``apps/``) and is the working directory (``boot.py``, ``main.py`` run
       from it)
   * - ``/SD:``
     - the SD card, if one mounts (FAT or exFAT; it is never formatted)

USB
---

- Both volumes are USB drives (mass storage, LUN 0 FLASH, LUN 1 SD card).
- While the board writes a volume (a ``file_sink`` at the end of a capture) the host sees the
  medium removed, for at least 3 s, and reads it afresh when it comes back. Copy scripts while
  no flowgraph writes.
- The REPL is on the CDC-ACM port,
  ``/dev/serial/by-id/usb-Zephyr_Project_ESP-SDR_MicroPython_<serial>-if00``.

Running an export
-----------------

::

   >>> exec(open("rx_gui.py").read())

Or name it ``main.py`` to run it at boot instead of the launcher. ``mpremote`` and
``pyboard.py`` work too, but they soft-reset the board when they connect (into the raw REPL,
which does not start the launcher).

Launcher and apps
=================

This section is on the page `Launcher and apps <../../doc/apps/micropython/launcher.md>`__.

Without a display
=================

This section is on the page `Launcher and apps <../../doc/apps/micropython/launcher.md>`__.

GRC blocks
==========

This section is on the page `GRC blocks and packet flowgraphs <../../doc/apps/micropython/grc-blocks.md>`__.

Packet flowgraphs
=================

This section is on the page `GRC blocks and packet flowgraphs <../../doc/apps/micropython/grc-blocks.md>`__.

The esdr module
===============

This section is on the page `The esdr module and bench scripts <../../doc/apps/micropython/esdr-module.md>`__.

Bench scripts
=============

This section is on the page `The esdr module and bench scripts <../../doc/apps/micropython/esdr-module.md>`__.

Bundled apps
************

Data link
=========

This section is on the page `Bundled apps: Data link and Pcap <../../doc/apps/micropython/apps-datalink-pcap.md>`__.

Pcap
====

This section is on the page `Bundled apps: Data link and Pcap <../../doc/apps/micropython/apps-datalink-pcap.md>`__.

Scan
====

This section is on the page `Bundled apps: Scan <../../doc/apps/micropython/apps-scan.md>`__.

Boards
******

ESP32-C5 bench coordinator
==========================

This section is on the page `Boards: ESP32-C5 coordinator and badges <../../doc/apps/micropython/boards-c5-badges.md>`__.

WHY2025 badge
=============

This section is on the page `Boards: ESP32-C5 coordinator and badges <../../doc/apps/micropython/boards-c5-badges.md>`__.
The image carries the C6's ``osmosdr_serial`` image (``CONFIG_ESDR_C6_IMAGE``) and checks the C6's
flash by MD5 at every boot, writing it on a mismatch: `WHY2025 badge <../../doc/apps/why2025.md>`__.
``esdr.c6_update(force=False)`` does it again (``force=True`` writes anyway). It needs the radio
link's UART: ``OSError(EBUSY)`` once the radio was used in this boot, so call it first or reset.
It resets the badge keyboard controller with the C6's enable: reboot afterwards to use the keyboard.
``CONFIG_ESDR_C6_UPDATE_AT_BOOT=n`` leaves a C6 with an image of its own alone.

MCH2022 badge
=============

This section is on the page `Boards: ESP32-C5 coordinator and badges <../../doc/apps/micropython/boards-c5-badges.md>`__.

VIEWE ESP32-S31
===============

This section is on the page `Boards: VIEWE ESP32-S31 <../../doc/apps/micropython/boards-s31.md>`__.

How it is built
***************

MicroPython module
==================

- MicroPython is a Zephyr module, as in
  `mp-lvgl-example <https://github.com/cyber-murmel/mp-lvgl-example>`__: ``CONFIG_MICROPYTHON``
  builds its Zephyr port as the ``micropython`` library, which provides ``main()``, with this
  app's configuration header, manifest and C modules (``cmod/``).
- ``modules/micropython`` is the ``zsdr`` branch of cyber-murmel's fork: the ``mp-lvgl`` branch
  the example pins, its port change split into single commits, and this app's own.
- ``mpy_module.cmake`` changes the module's build where this app needs it:

  - the bundled apps' index for the manifest;
  - the USB device left to the app;
  - a copy of the port's ``zephyr_filesystem.c`` (a volume stays mounted across soft resets
    instead of being powered off and on);
  - LVGL's allocator replaced by ``src/lv_mem_mp.c``;
  - on the S3s the port's ``main()`` compiled as ``real_main()`` for ``src/boot.c``.

Memory and runtime
==================

- MicroPython runs in its own thread with its stack in the SRAM above the receive ring's banks;
  the ring needs the DRAM image to end below them. Most of the Python heap (5 MiB) is PSRAM.
- ``src/setjmp.S`` replaces the ROM's ``setjmp``, whose window spill traps into Zephyr on every
  ``try`` and garbage collection (`multiapp internals <../../doc/apps/multiapp-internals.md>`__).
- USB is the shared device of ``lib/app_common``: CDC-ACM console, mass storage, DFU.

Configuration
=============

- ``prj.conf`` has what all boards share, ``socs/esp32s3_procpu.conf`` what both S3 boards share,
  ``boards/<board>.conf`` the rest.
- The C5 builds ``cmod/esdr_c5.c`` instead of the S3's engines and helpers, freezes
  ``manifest_c5.py`` and runs MicroPython from the port's own ``main()``, as the P4 and the
  ESP32 do.

See also
********

- `GFSK and Bluetooth LE <../../doc/modem/gfsk.md>`__: the packet flowgraphs' GFSK receiver.
- `pcap <../pcap/README.rst>`__ and `pcap internals <../../doc/apps/pcap-internals.md>`__: the
  capture behind the Pcap app.
- `osmosdr_serial <../osmosdr_serial/README.rst>`__: the WHY2025 badge's radio.
- `multiapp <../multiapp/README.rst>`__: MicroPython as an app among the others.
- `MCH2022 badge <../../doc/apps/mch2022.md>`__: the badge's RP2040 and FPGA.
- `Crystal calibration <../../doc/radio/crystal-calibration.md>`__: what ``ltecal`` measures.
- `Apps <../../doc/apps/index.md>`__: DFU updates and recovery.

.. nav-start

Previous: `multiapp internals: other chips, bugs, Zephyr changes and risks <../../doc/apps/multiapp-internals-chips-bugs.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `micropython reference <../../doc/apps/micropython/index.md>`__

.. nav-end
