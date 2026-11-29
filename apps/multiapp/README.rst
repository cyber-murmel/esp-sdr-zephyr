.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_multiapp:

########
multiapp
########

.. nav-start

Previous: `pcap internals <../../doc/apps/pcap-internals.md>`__ · Up: `Applications <../../doc/apps/index.md>`__ · Next: `multiapp reference <../../doc/apps/multiapp/index.md>`__

.. nav-end

One firmware that runs the others, on the ESP32-S3 and the ESP32-S31.

Overview
********

One image runs the other apps as Zephyr loadable extensions (llext), with the USB classes they
need living in the image itself. How it does that is in
`multiapp internals <../../doc/apps/multiapp-internals.md>`__.

- ``capture``, ``rfprobe``, ``wpan``, ``stream``, ``osmosdr``, ``link`` and ``micropython`` run
  as extensions, built from their own sources.
- They load from their files on a FAT volume in the flash, with copies built into the image as
  the fallback (`Apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__).
- ``hello`` (``ext/hello.c``) is the loader check; ``hello atomic`` tests atomics in PSRAM from
  both CPUs.
- An extension's code and data are loaded into PSRAM and run from there.
- One app runs at a time. ``multiapp run`` stops the running app, unloads it and the modules
  the next app does not need (the Wi-Fi driver, the SDR) and starts the next in place, when the
  two are compatible; otherwise, and when anything refuses to stop, it reboots into it
  (``multiapp-internals``, Unloading).
- USB enumerates once per boot: the classes an app needs besides the CDC-ACM shell and DFU come with
  a reboot into it, so an app with another USB profile or one that takes the console (MicroPython)
  is a reboot.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board
     - Chip
     - Notes
   * - XIAO ESP32S3
     - ESP32-S3
     - see `MicroPython <../../doc/apps/multiapp/micropython-and-wifi.md>`__
   * - Hackaday Communicator
     - ESP32-S3
     - see `MicroPython <../../doc/apps/multiapp/micropython-and-wifi.md>`__
   * - ESP32-S31-Function-CoreBoard-1
     - ESP32-S31
     - see `ESP32-S31`_

ESP32-S31
=========

- On the ESP32-S31-Function-CoreBoard-1 the host boots into ``osmosdr_hs``, the SDR on the
  board's USB 2.0 HS port J4 (``CONFIG_MULTIAPP_AUTOSTART`` in the board's configuration file).
- ``hello``, ``capture``, ``rfprobe`` and ``micropython`` are the other apps, and the radio is one module, ``sdr``
  (`Modules <../../doc/apps/multiapp/adding-an-app.md>`__). ``multiapp run`` switches among ``hello``, ``capture`` and ``rfprobe`` in place; to and from
  ``osmosdr_hs``, whose USB profile differs, and to and from ``micropython``, a console app, it reboots. The in-place switches
  ran on the CoreBoard in the hot-swap round (100 cycles rfprobe and hello without a reboot, ``capture`` in place, 20 in-place
  restarts of ``osmosdr_hs``) and were not run again after the network host came; the reboots to and from ``micropython`` run in
  the HIL suite ``pytest/test_multiapp_s31.py``.
- J4's VBUS is the board's own: connect it with VBUS cut, as
  `osmosdr_hs <../osmosdr_hs/README.rst>`__ explains.
- The shell is on a CDC-ACM port of J4; the console and the log stay on the UART port.
- Flash (16 MB, ``boards/partitions_s31.dtsi``): MCUboot and two 3840 KiB slots in the lower 8 MB
  (Espressif's table), a 16 KiB ``calibration`` partition at 0x7e0000 for the crystal calibration
  (settings on ZMS), and the FAT volume in the upper 8 MB at 0x800000.
- The extensions are RISC-V relocatable objects and their code runs where llext writes it, in
  PSRAM; ``osmosdr_hs`` keeps its USB batches in internal RAM
  (`multiapp internals <../../doc/apps/multiapp-internals.md>`__).
- The CoreBoard is a network host (Ethernet, mDNS) and answers MCUmgr over UDP on port 4996 after
  ``mcumgr arm <minutes>`` on its shell (or an SSH session): ``west mcumgr`` uploads signed images and files. The images are signed
  with the project's own key, not MCUboot's: `doc/dev/network-services.md <../../doc/dev/network-services.md>`__.
- It also runs an SSH server (port 22, public key login only with ssh-ed25519 or ecdsa-sha2-nistp256 keys, no RSA at all; one client at a time,
  the next ones wait; the Zephyr shell on the session, ``ssh <host> '<command>'``): ``ssh hostkey`` prints
  the ECDSA host key's fingerprint, ``ssh key add "<authorized_keys line>"`` (or ``/FLASH:/ssh/authorized_keys``) lets a key in, and ``mcumgr arm`` works from the session
  (`phase 3 <../../doc/dev/network-services.md>`__).
- ``multiapp run micropython`` reboots into MicroPython (a file of the volume, 1 MB; the REPL on the CDC-ACM port, and a plain
  ``ssh <host>`` lands in the REPL while ``ssh <host> shell`` stays the Zephyr shell): see `MicroPython on the S31 <../../doc/apps/multiapp/micropython-and-wifi.md>`__ and
  `phase 4 <../../doc/dev/network-services.md>`__.
- Host tools and the SoapySDR module find its stream as they find the standalone app's
  (``esdr_usb -s <serial> info``).

Building and flashing
*********************

How ``west dfu`` and esptool recovery work is in `Applications <../../doc/apps/index.md>`__,
"DFU updates".

XIAO ESP32S3
============

.. code-block:: console

   west build -d build/multiapp --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/multiapp
   west flash -d build/multiapp            # first install
   west dfu --storage -d build/multiapp    # the apps' files: the FAT volume

- Later, ``west dfu -d build/multiapp`` updates the image and ``west dfu --storage`` the volume.
- A new image needs its volume too (`Apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__).
- ``west dfu --esptool [--storage]`` writes MCUboot, the image (and the volume) with esptool,
  without the boot button: the running app hands the USB port to the USB-Serial-JTAG first (shell
  command ``usj``).

ESP32-S31-Function-CoreBoard-1
==============================

.. code-block:: console

   west build -d build/multiapp-s31 --sysbuild -b esp32s31_function_coreboard/esp32s31/hpcore esp-sdr-zephyr/apps/multiapp
   west flash -d build/multiapp-s31 --esp-device /dev/serial/by-id/usb-Silicon_Labs_CP2102N_*   # first install, UART
   west dfu --storage -d build/multiapp-s31    # the apps' files, over J4

Later updates go over J4 with ``west dfu``, as on the S3 (``west dfu --esptool`` is the S3's).

Under ``west twister`` the build directory is long (the board, the toolchain, the app's path and the scenario's name
under ``--outdir``; more in a git worktree), and MicroPython's frozen modules do not build in one of more than 255
bytes for the longest of them: mpy-cross takes the path of its output file for a name, and says "RuntimeError: name too
long" a few minutes into the build. The configure step now stops at once, naming the path. Give twister
``--short-build-path``, which builds in a short symbolic link of the directory, or a shorter ``--outdir``:

.. code-block:: console

   west twister -p esp32s31_function_coreboard/esp32s31/hpcore -T esp-sdr-zephyr/apps/multiapp \
       -s sample.esp_sdr.multiapp --short-build-path --build-only

The S31 multiapp has no 80 MS/s mode (``cfg.wide4``, ``CONFIG_ESP_SDR_DIAG16_WIDE4``): its start-up test takes bursts of the
dump engine into the capture bank, and in this image the bank is TCM group 2, which is also the diag16 ring and the DAC
reader's (``ESP_SDR_S31_GROUP2`` without the half duplex layout), so Kconfig keeps the option off (forced on, it warns
and the image is the same). Its apps that use diag16, ``rfprobe`` and ``osmosdr_hs``, receive 8+8 bit at up to 40 MS/s.
The 80 MS/s receive is ``apps/vrt_49_2``'s, in the half duplex layout.

The S31 image is signed with the project's own ED25519 key when ``ESDR_SIGNING_KEY`` in the environment names its
file: a file that does not exist stops the configure step, which says how to make one. Without the variable
MCUboot is built with its public development key and the configure step warns: anybody can sign an image that
bootloader boots, so that is for the bench, as in CI and the release
(`doc/dev/network-services.md <../../doc/dev/network-services.md>`__, "The signing key").

Usage
*****

Shell
=====

Example session
---------------

On the CDC-ACM shell:

.. code-block:: none

   uart:~$ multiapp list
   hello          3448 bytes, file 3448 bytes
   capture        5124 bytes, file 5124 bytes
   rfprobe        8596 bytes, file 8596 bytes
   wpan          18216 bytes, file 18216 bytes
   stream    30264 bytes, file 30264 bytes
   osmosdr       17900 bytes, file 17900 bytes
   link          81320 bytes, file 81320 bytes
   uart:~$ multiapp run rfprobe
   rfprobe: rebooting into it (unmount the drive on the PC first, if it wrote to it)
   (with an app of the same USB profile loaded, or none: "rfprobe: started", no reboot)

and, on the shell of the boot into it:

.. code-block:: none

   uart:~$ multiapp info
   host 0.1.0, build 8a61693d
   boot: rfprobe, start 0, USB profile 0x4
   rfprobe (file): text 3002 at 0x42167c5c, data 448, bss 4, rodata 872, 6067 bytes in heaps
     command probe
   uart:~$ probe f 2437
   f 2437 ret 0

Commands
--------

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``multiapp list``
     - each app's file next to the built-in copy (``differs`` when they are not the same)
   * - ``multiapp run <name>``
     - starts the app. With another app loaded it stops and unloads that one and the modules the new
       app leaves out, then loads the new one, without a reboot, if both have the same USB profile
       (the drive is in all but ``stream``'s), neither takes the console, and the running app ends
       (its ``main()`` returns or its ``multiapp_app_stop()`` makes it). Otherwise it reboots into
       the app. An error after the unload began reboots too. The shell stays up for an in-place
       switch.
   * - ``multiapp info``
     - the host's build id, the stack its ``main()`` used, the loaded app's origin, sizes and
       commands, the uptime, the area's owner, and a line per heap (module_heap, module_high_heap,
       bank2_heap in a BANK2 boot, psram_code and psram_data, or psram_ext on the S31, kernel):
       free, largest free block, used, peak. A soak watches these and the uptime, which only grows
       without a reboot
   * - ``multiapp stage list|put|data|end|load|revert``
     - hot-swaps a stage of the running app for a kernel (see below)
   * - ``multiapp crash``
     - what ended the previous boot (fatal error, watchdog, how far a boot into an app got) and
       the USB thread's stack use in the last DFU download

- The app's root commands (``probe`` here) answer as in the standalone app.
- ``CONFIG_MULTIAPP_AUTOSTART`` names an app to start at every boot.

Hot-swapping a stage
====================

This section is on the page `Hot-swapping a stage and apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__.

Apps as files
=============

This section is on the page `Hot-swapping a stage and apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__.

MicroPython
===========

This section is on the page `MicroPython and the Wi-Fi driver module <../../doc/apps/multiapp/micropython-and-wifi.md>`__.

Wi-Fi driver module
===================

This section is on the page `MicroPython and the Wi-Fi driver module <../../doc/apps/multiapp/micropython-and-wifi.md>`__.

Adding an app
=============

This section is on the page `Adding an app <../../doc/apps/multiapp/adding-an-app.md>`__.

See also
********

- `multiapp internals <../../doc/apps/multiapp-internals.md>`__: how the host loads apps, its
  memory and its measurements.
- `Testing <../../doc/dev/testing.md>`__: the desk checks ``sample.esp_sdr.multiapp.*``.
- `micropython <../micropython/README.rst>`__, `osmosdr_hs <../osmosdr_hs/README.rst>`__.
- `Applications <../../doc/apps/index.md>`__: DFU updates and esptool recovery.

.. nav-start

Previous: `pcap internals <../../doc/apps/pcap-internals.md>`__ · Up: `Applications <../../doc/apps/index.md>`__ · Next: `multiapp reference <../../doc/apps/multiapp/index.md>`__

.. nav-end
