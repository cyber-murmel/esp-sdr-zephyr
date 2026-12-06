.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_multiapp:

########
multiapp
########

.. nav-start

Previous: `Receive bench internals <../../doc/apps/rxbench-internals.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `multiapp reference <../../doc/apps/multiapp/index.md>`__

.. nav-end

One image that runs the other apps as loadable extensions, on the ESP32-S3 and the ESP32-S31.
Read it to flash multiapp, list and start apps from the shell, and see what differs per chip.

Overview
********

One image runs the other apps as Zephyr loadable extensions (llext). The USB classes they need
live in the image itself. How the loader does that is in
`multiapp internals <../../doc/apps/multiapp-internals.md>`__.

- These apps run as extensions, built from their own sources: capture, rfprobe, wpan, vrt_49_2,
  osmosdr, link and micropython.

- They load from their files on a FAT volume in the flash, with copies built into the image as
  the fallback (`Apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__).
- ``hello`` (``ext/hello.c``) is the loader check; ``hello atomic`` tests atomics in PSRAM from
  both CPUs.
- An extension's code and data are loaded into PSRAM and run from there.
- One app runs at a time. ``multiapp run`` stops the running app and unloads it, and the modules
  the next app does not need (the Wi-Fi driver, the SDR).
- It then starts the next app in place, when the two are compatible. Otherwise, and when
  anything refuses to stop, it reboots into the next app
  (`Unloading <../../doc/apps/multiapp-internals-mechanism.md#unloading>`__).
- USB enumerates once per boot. The classes an app needs besides the CDC-ACM shell and DFU come
  with a reboot into it. So an app with another USB profile, or one that takes the console
  (MicroPython), is a reboot.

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

- On the ESP32-S31-Function-CoreBoard-1 the loader boots into ``osmosdr``, the SDR on the
  board's USB 2.0 HS port J4 (``CONFIG_MULTIAPP_AUTOSTART`` in the board's configuration file).
- The other apps are ``hello``, ``capture`` and ``rfprobe``. ``micropython`` is a fourth.
- The radio is one module, ``sdr`` (`Modules <../../doc/apps/multiapp/adding-an-app.md>`__).
- J4's VBUS is the board's own: connect it with VBUS cut, as
  `osmosdr <../osmosdr/doc/s31.rst>`__ explains.
- The shell is on a CDC-ACM port of J4; the console and the log stay on the UART port.
- Flash is 16 MB. The lower 8 MB hold MCUboot and two 3840 KiB slots (Espressif's table).
- A 16 KiB ``calibration`` partition holds the crystal calibration. The FAT volume is in the
  upper 8 MB (offsets in `Flash layout <../../doc/dev/flash-layout.md>`__).
- Host tools and the SoapySDR module find its stream as they find the standalone app's
  (``esdr_usb -s <serial> info``).

Build and flash
***************

How ``west dfu`` and esptool recovery work is in `Build and flash <../../doc/apps/build-and-flash.md>`__,
"DFU updates".

XIAO ESP32S3
============

.. code-block:: console

   west build -d build/multiapp --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/multiapp
   west flash -d build/multiapp            # first install
   west dfu --storage -d build/multiapp    # the apps' files: the FAT volume

- The loader boots into ``osmosdr`` (``CONFIG_MULTIAPP_AUTOSTART`` in the board's configuration
  file); ``multiapp run micropython`` starts MicroPython's launcher.
- Later, ``west dfu -d build/multiapp`` updates the image and ``west dfu --storage`` the volume.
- A new image needs its volume too (`Apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__).
- ``west dfu --esptool [--storage]`` writes MCUboot, the image and optionally the volume with
  esptool, without the boot button.
- The running app first hands the USB port to the USB-Serial-JTAG (shell command ``usj``).

ESP32-S31-Function-CoreBoard-1
==============================

.. code-block:: console

   west build -d build/multiapp-s31 --sysbuild -b esp32s31_function_coreboard/esp32s31/hpcore esp-sdr-zephyr/apps/multiapp
   west flash -d build/multiapp-s31 --esp-device /dev/serial/by-id/usb-Silicon_Labs_CP2102N_*   # first install, UART
   west dfu --storage -d build/multiapp-s31    # the apps' files, over J4

Later updates go over J4 with ``west dfu``, as on the S3 (``west dfu --esptool`` is the S3's).

The S31 image is signed with the project's own ED25519 key:

- When ``ESDR_SIGNING_KEY`` in the environment names its file, the build uses that key. A file
  that does not exist stops the configure step, which says how to make one.
- Without the variable, MCUboot is built with its public development key and the configure step
  warns. Anybody can sign an image that bootloader boots, so that is for the bench, as in CI and
  the release (`The signing key <../../doc/dev/network-services.md>`__).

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
   vrt_49_2      30264 bytes, file 30264 bytes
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
     - starts the app, in place or by a reboot (below)
   * - ``multiapp info``
     - the loader's build id, the loaded app and its heaps (below)
   * - ``multiapp stage list|put|data|end|load|revert``
     - hot-swaps a stage of the running app for a kernel
   * - ``multiapp crash``
     - what ended the previous boot (below)

- The app's root commands (``probe`` here) answer as in the standalone app.
- ``CONFIG_MULTIAPP_AUTOSTART`` names an app to start at every boot.
- ``multiapp run`` with another app loaded stops and unloads that one, and the modules the new
  app leaves out. It then loads the new one without a reboot, when all three hold:

  - both apps have the same USB profile (the drive is in all but ``vrt_49_2``'s);
  - neither takes the console;
  - the running app ends (its ``main()`` returns or its ``multiapp_app_stop()`` makes it).

- Otherwise ``multiapp run`` reboots into the app, and an error after the unload began reboots
  too. The shell stays up for an in-place switch.
- ``multiapp info`` also prints the stack its ``main()`` used, the loaded app's origin, sizes and
  commands, the uptime, the area's owner, and a line per heap.
- A line per heap gives free, largest free block, used and peak. A soak watches these and the
  uptime, which only grows without a reboot.
- ``multiapp crash`` also prints the USB thread's stack use in the last DFU download. What ended
  the previous boot is a fatal error, a watchdog, or how far a boot into an app got.
- The stage commands are on the page `Hot-swapping a stage and apps as files
  <../../doc/apps/multiapp/hot-swap-and-files.md>`__.

On the ESP32-S31
================

``multiapp run`` switches in place or reboots, as this table shows:

.. list-table::
   :header-rows: 1

   * - Switch
     - How
   * - among ``hello``, ``capture`` and ``rfprobe``
     - in place
   * - to and from ``osmosdr`` (its USB profile differs)
     - reboot
   * - to and from ``micropython`` (a console app)
     - reboot

- The CoreBoard is a network host (Ethernet, mDNS). After ``mcumgr arm <minutes>`` on its shell
  (or an SSH session) it answers MCUmgr over UDP on port 4996.
- ``west mcumgr`` then uploads signed images and files. The images are signed with the project's
  own key, not MCUboot's (`Network services <../../doc/dev/network-services.md>`__).
- It also runs an SSH server (`SSH server <../../doc/dev/network-services.md>`__): key login only,
  with the Zephyr shell on the session. ``ssh <host> '<command>'`` runs one command.
- ``ssh hostkey`` prints the ECDSA host key's fingerprint. ``ssh key add "<authorized_keys line>"``
  (or ``/FLASH:/ssh/authorized_keys``) lets a key in, and ``mcumgr arm`` works from the session.
- ``multiapp run micropython`` reboots into MicroPython: a file of the volume, 1 MB, the REPL on
  the CDC-ACM port.
- More: `MicroPython on the S31 <../../doc/apps/multiapp/micropython-and-wifi.md>`__ and
  `the REPL over SSH <../../doc/dev/network-services.md>`__.
- A plain ``ssh <host>`` lands in the REPL, while ``ssh <host> shell`` stays the Zephyr shell.

Results
*******

In-place switching on the ESP32-S31 CoreBoard, measured before the network host was added and
not run again since (`log <../../doc/apps/multiapp-internals-mechanism.md#unloading>`__):

- 100 cycles of ``rfprobe`` and ``hello`` without a reboot (M).
- ``capture`` in place (M).
- 20 in-place restarts of ``osmosdr`` (M).

The reboots to and from ``micropython`` run in the HIL suite ``pytest/test_multiapp_s31.py``.

Limitations
***********

- The S31 multiapp has no 80 MS/s mode (``cfg.wide4``, ``CONFIG_ESP_SDR_DIAG16_WIDE4``).
- Its apps that use diag16, ``rfprobe`` and ``osmosdr``, receive 8+8 bit at up to 40 MS/s
  (`M <../../doc/dev/rate-measurements.md>`__).
- The 80 MS/s receive is ``apps/vrt_49_2``'s, in the half duplex layout.

Internals
*********

- Why the S31 has no such mode: its start-up test takes snapshots of the dump engine into the
  bank. In this image the bank is TCM group 2, which is also the diag16 ring and the DAC
  reader's (``ESP_SDR_S31_GROUP2`` without the half duplex layout).
- So Kconfig keeps the option off. Forced on, it warns, and the image is the same.
- The S31 partition table is ``lib/app_common/dts/partitions_s31.dtsi``. Settings live on ZMS.
- The extensions are RISC-V relocatable objects. Their code runs where llext writes it, in PSRAM.
  ``osmosdr`` keeps its USB batches in internal RAM
  (`multiapp internals <../../doc/apps/multiapp-internals.md>`__).
- The SSH server takes public key login only, with ssh-ed25519 or ecdsa-sha2-nistp256 keys and
  no RSA at all.
- One client is served at a time and the next ones wait. ``ssh <host> shell`` and ``ssh <host>``
  differ as the Usage section says.
- The heap lines of ``multiapp info`` are ``module_heap`` and ``module_high_heap``. A BANK2 boot
  adds ``bank2_heap``. Then come ``psram_code`` and ``psram_data`` (``psram_ext`` on the S31),
  and the kernel's.

Pitfall: a long build path
==========================

Under ``west twister`` the build directory is long: the board, the toolchain, the app's path and
the scenario's name under ``--outdir``, and more in a git worktree.

- **Cause:** MicroPython's frozen modules do not build in a build directory of more than 255
  bytes for the longest of them. mpy-cross takes the output file's path for a name.
- **Symptom:** mpy-cross says "RuntimeError: name too long" a few minutes into the build.
- **Fix:** the configure step stops at once, naming the path. Give twister
  ``--short-build-path``, which builds in a short symbolic link of the directory, or a shorter
  ``--outdir``:

.. code-block:: console

   west twister -p esp32s31_function_coreboard/esp32s31/hpcore -T esp-sdr-zephyr/apps/multiapp \
       -s sample.esp_sdr.multiapp --short-build-path --build-only

See also
********

- `multiapp internals <../../doc/apps/multiapp-internals.md>`__: how the loader loads apps, its
  memory and its measurements.
- `Hot-swapping a stage and apps as files <../../doc/apps/multiapp/hot-swap-and-files.md>`__:
  the stage commands and the volume.
- `MicroPython and the Wi-Fi driver module <../../doc/apps/multiapp/micropython-and-wifi.md>`__:
  the REPL, Wi-Fi and coex.
- `Adding an app <../../doc/apps/multiapp/adding-an-app.md>`__: extensions, kernels and modules.
- `Testing <../../doc/dev/testing.md>`__: the desk checks ``sample.esp_sdr.multiapp.*``.
- `Build and flash <../../doc/apps/build-and-flash.md>`__: DFU updates and esptool recovery.

.. nav-start

Previous: `Receive bench internals <../../doc/apps/rxbench-internals.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `multiapp reference <../../doc/apps/multiapp/index.md>`__

.. nav-end
