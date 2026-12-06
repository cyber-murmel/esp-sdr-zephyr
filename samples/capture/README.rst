.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_capture:

#######
capture
#######

.. nav-start

Previous: `Web flasher <../../doc/apps/flasher.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `Capture sample internals <../../doc/apps/capture-internals.md>`__

.. nav-end

App type: standalone (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

A fixed survey of raw I/Q snapshots from the Wi-Fi receiver, printed as numbers and a text
spectrum, on ESP32-S3, ESP32-C6, ESP32-C5, ESP32-S31 and ESP32 boards. Read it to run the survey,
read its output and see which steps each chip skips. You need one of those boards.

Overview
********

The app captures snapshots of raw baseband I/Q samples from the Wi-Fi receiver of an ESP32 chip
(see Hardware) with the ``esp-sdr`` module. For each step of a fixed survey it prints what
Output format lists.

The survey covers:

- Wi-Fi channels 1, 6 and 11 at 80, 40 and 16 MS/s;
- a wide and a narrow low-pass filter at 2412 MHz;
- 1900 MHz through the 5/6 LO mode (`Tuning <../../doc/radio/tuning.md>`__ explains the
  divider).

The survey repeats every 10 seconds. `Snapshots <../../doc/samples/snapshots.md>`__ describes
the capture behind it.

Hardware
********

Attach an antenna to see more than the receiver noise floor. The survey adapts to each chip:

.. list-table::
   :header-rows: 1

   * - Board target
     - Chip
     - Notes
   * - ``xiao_esp32s3``
     - ESP32-S3
     - every step
   * - ``xiao_esp32c6/esp32c6/hpcore``
     - ESP32-C6
     - captures at 80 MS/s only: skips the 40 and 16 MS/s steps; the sample clamps filters to 12 to 54 MHz
   * - ``waveshare_esp32c5_zero/esp32c5/hpcore``
     - ESP32-C5
     - skips the 16 MS/s and 1900 MHz steps; more limits below the table
   * - ``esp32s31_function_coreboard/esp32s31/hpcore``
     - ESP32-S31
     - skips the 16 MS/s step; no divided LO, so no 1900 MHz step
   * - ``ues31s043h800v480c_u/esp32s31/hpcore``
     - ESP32-S31
     - as the board above
   * - ``mch2022/esp32/procpu``
     - ESP32 (the MCH2022 badge)
     - console through its RP2040
   * - ``communicator_badge/esp32s3/procpu``, ``why2025_badge/esp32c6/hpcore``
     - ESP32-S3 (Hackaday Communicator), ESP32-C6 (the WHY2025 badge's)
     - as the XIAO ESP32S3 and the XIAO ESP32C6 above

On the ESP32-C5 the sample clamps to 11 to 48 MHz, there is no divided LO and there is no lock below 2150 MHz.

`Filters <../../doc/radio/filters.md>`__ has the low-pass ranges of each chip, and `Tuning <../../doc/radio/tuning.md>`__ the lock ranges.

Build and flash
***************

.. code-block:: console

   west build -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/samples/capture
   west flash

   # ESP32-S31 (both boards): MCUboot, see below
   west build -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/samples/capture
   west flash

The ESP32-S31 images boot through MCUboot, built by sysbuild, and ``west flash`` writes both
(`Flash layout <../../doc/dev/flash-layout.md>`__). The app has no software reset, no shell and no
watchdog: a fatal error halts. The `internals <../../doc/apps/capture-internals.md>`__ say why that
is safe.

`Build and flash <../../doc/apps/build-and-flash.md>`__ has the steps all apps share.

Output format
*************

Each survey step prints:

- tuning, sample rate, low-pass filter code and the measured capture rate;
- DC offset, mean power in dBFS, peak magnitude and clipped samples;
- a 64-column spectrum from -fs/2 to +fs/2 (Welch average of 256-point FFTs), scaled between
  its lowest and highest column in dBFS per bin.

The capture time includes arming and polling, a few microseconds on top of the snapshot length.

Sample output
=============

From a XIAO ESP32S3 without antenna: receiver noise shaped by the analog low-pass filter
(compare ``lpf 0`` and ``lpf 60``).

.. code-block:: console

   esp-sdr rx: ready
   esp-sdr rx: 2412 MHz, 80 MS/s, lpf -1, 4096 samples in 60 us
     dc +3.7/+20.1, power -26.1 dBFS, peak 85, clipped 0
     |  ... .          ...:-+#%%%@@@@@@@@@@@@%%#=::....         .   ..| -77..-42 dBFS/bin
   esp-sdr rx: 2437 MHz, 40 MS/s, lpf -1, 4096 samples in 102 us
     dc +0.3/-3.5, power -26.5 dBFS, peak 81, clipped 0
     |      ....::--*+++*****++**@+*****+*++++*++**+*+++-::.... . .   | -76..-32 dBFS/bin
   esp-sdr rx: 2462 MHz, 16 MS/s, lpf -1, 4096 samples in 256 us
     dc -2.5/+8.0, power -26.1 dBFS, peak 70, clipped 0
     |+****+=+=*=:=-:-:-=--=-+# :++=+%@+==:--=:--:---::---=+=*++*+****| -53..-45 dBFS/bin
   esp-sdr rx: 2412 MHz, 80 MS/s, lpf 0, 4096 samples in 51 us
     dc +0.6/+21.6, power -20.6 dBFS, peak 162, clipped 0
     | ..= ::.:@::.:::-::.:::-:-:::---=::-::-::#:.:.::-.:::::..... .  | -48..-32 dBFS/bin
   esp-sdr rx: 2412 MHz, 80 MS/s, lpf 60, 4096 samples in 51 us
     dc +4.1/+25.1, power -27.7 dBFS, peak 67, clipped 0
     |     ..  ..     . ..  ..:+#%%%%%@%%%%%*:..... . .   .   ..   .. | -77..-41 dBFS/bin
   esp-sdr rx: 1900 MHz, 80 MS/s, lpf -1, 4096 samples in 54 us
     dc +252.3/-128.1, power -34.8 dBFS, peak 276, clipped 0
     |.... . .....  .....:.:+#%@%@@%%@@@@@%%%%#=-:... ....  .... .....| -77..-51 dBFS/bin
   esp-sdr rx: survey done, 0 failed

Results
*******

The sample output above is one survey on a XIAO ESP32S3 without antenna (M). The mean power is
-26.1 dBFS at 2412 MHz and 80 MS/s with the PHY's low-pass, ``lpf -1``, and -20.6 dBFS with the
widest one, ``lpf 0``. The 1900 MHz step shows a DC offset of +252.3/-128.1 (M).

Limitations
***********

- Without an antenna the survey shows only the receiver noise floor.
- Each chip skips the steps listed under Hardware.
- The S31 images have no shell and no watchdog, so a fatal error halts them.

See also
********

- `Snapshots <../../doc/samples/snapshots.md>`__: the snapshot the survey uses.
- `Filters <../../doc/radio/filters.md>`__: the analog low-pass filter and its codes.
- `Impairments <../../doc/radio/impairments.md>`__: the DC offset, as at 1900 MHz above.
- `rfprobe <../../tests/bench/rfprobe/README.rst>`__: the radio bench probe.
- `Flash layout <../../doc/dev/flash-layout.md>`__: the S31 partition table.

.. nav-start

Previous: `Web flasher <../../doc/apps/flasher.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `Capture sample internals <../../doc/apps/capture-internals.md>`__

.. nav-end
