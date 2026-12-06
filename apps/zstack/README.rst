.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_zstack:

######
zstack
######

.. nav-start

Previous: `wpan <../../tests/bench/wpan/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `ubertooth <../ubertooth/README.rst>`__

.. nav-end

App type: standalone (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

A Zigbee coordinator with the Z-Stack ZNP serial protocol: a Zigbee USB stick for the XIAO
ESP32-C6. Read it to flash the stick and point a Zigbee host at it.

Overview
********

.. term-ok

- It speaks the MT serial protocol of TI's Z-Stack 3.x network processor. MT stands for monitor
  and test.
- Hosts written for a CC2652 stick can drive it, such as zigbee2mqtt with ``adapter: zstack``
  and zigpy-znp.
- The image is our own: no TI code, the Zigbee layers are written for this repository
  (``lib/zigbee``, ``include/zigbee``).
- ``Z-Stack`` on this page always means the protocol, not TI's image.

Hardware
********

A XIAO ESP32-C6, with its chip antenna or the U.FL port (`Build and flash`_).

Host link and console
=====================

- The host link is USB-Serial-JTAG (``/dev/ttyACM*``).
- The console and logs are on UART0 (D6 TX, D7 RX).
- A soft reset (``SYS_RESET_REQ``) restarts the ZNP state and sends ``SYS_RESET_IND`` without
  rebooting the chip, because a reboot would re-enumerate USB under the host's open port.

Build and flash
***************

ESP32-C6 over USB-Serial-JTAG:

.. code-block:: console

   west build -b xiao_esp32c6/esp32c6/hpcore esp-sdr-zephyr/apps/zstack
   west flash --esp-device /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_<mac>-if00

- The build uses the chip antenna by default; add ``-DCONFIG_XIAO_ESP32C6_EXT_ANTENNA=y`` to build
  for the U.FL port.
- Unit tests of the protocol layer run on the host: ``tests/unit/zigbee_znp``
  (`Testing <../../doc/dev/testing.md>`__).

Usage
*****

Hosts and resets
================

Hosts that toggle DTR and RTS on connect reset the C6 (USB-Serial-JTAG):

.. list-table::
   :header-rows: 1

   * - Host
     - Setting
   * - zigpy-znp
     - set ``skip_bootloader: false``
   * - zigbee-herdsman (Zigbee2MQTT)
     - has no such option (see below)

- zigbee-herdsman pulses the lines when its first pings go unanswered.
- Linux drops them when the port closes, so the stick may restart once when Zigbee2MQTT starts
  or stops.
- The network comes back from flash by itself.

Addresses and NV storage
========================

- The IEEE address is the factory MAC with ``FFFE`` in the middle.
- NV items persist: the changes are written to flash about a second after the last one, and at
  once on ``SYS_RESET_REQ``.

Debugging
=========

``DEBUG_SET_THRESHOLD`` is MT subsystem 8, command 0. It streams to the host as ``DEBUG_MSG``
AREQs, in ASCII:

- with threshold 1 the stack events;
- with threshold 2 every frame the MAC sends or receives.

Results
*******

What works, by area. Devices next to the coordinator are done; one check on the bench is open.

- Serial protocol and storage: MT framing with resync, SREQ dispatch, ``SYS``, ``UTIL`` and the
  NV item store in the ``storage`` flash partition.
- Coordinator on the bench, with one check open:

  - the native radio backend, energy and active scans, beacon responses;
  - association with short address allocation and indirect delivery;
  - formation, restore and the NIB in Z-Stack 3.30's aligned layout;
  - the ``APP_CNF`` and ``ZDO`` commands;
  - the ``AF`` and ``DEBUG`` commands;
  - with hosts: zigpy-znp's complete app startup and zigbee-herdsman (Zigbee2MQTT) start,
    restore after a reboot, scan real networks and register their endpoints, and a lamp joins.

- Devices next to the coordinator, verified with a lamp (pair, announce, endpoint discovery,
  On/Off command with APS acknowledgement):

  - NWK security (AES-CCM*, frame counters written ahead to flash);
  - the trust center handing out the network key under the default link key;
  - secured data to and from direct neighbours with APS acknowledgements and duplicate rejection;
  - link status, rejoin, ZDO requests to devices, ``AF`` data and confirmations.

Limitations
***********

Not done for devices:

- routing (devices that are not direct neighbours);
- install codes and unique link keys, key switching;
- fragmentation, child aging;
- ``ZDO_MGMT_LQI_REQ`` style tables of the coordinator itself (they answer empty).

Not started: sleepy end devices (frame pending in the ACK); the ESP32-S3 software radio.

See also
********

- `IEEE 802.15.4 <../../doc/modem/ieee802154.md>`__: the software radio's PHY and driver.
- `wpan <../../tests/bench/wpan/README.rst>`__: the 802.15.4 test shell.
- `Testing <../../doc/dev/testing.md>`__: the unit tests.

.. nav-start

Previous: `wpan <../../tests/bench/wpan/README.rst>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `ubertooth <../ubertooth/README.rst>`__

.. nav-end
