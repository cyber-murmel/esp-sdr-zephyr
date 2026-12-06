.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_rfprobe:

#######
rfprobe
#######

.. nav-start

Previous: `Capture sample internals <../../../doc/apps/capture-internals.md>`__ · Up: `Apps <../../../doc/apps/index.md>`__ · Next: `rfprobe reference <../../../doc/apps/rfprobe/index.md>`__

.. nav-end

A radio bench probe for the ESP32-S3, the ESP32-C6, the ESP32-C5 and the ESP32-S31. Read it to
flash the probe, run the host tool and look up the shell commands. You need one of those boards
and, for two-board runs, their RF ports joined.

App type: standalone (see `Operating modes <../../../doc/samples/modes.md>`__ and the `glossary <../../../doc/glossary.md>`__).

Overview
********

A bench tool for the radio itself. The image only moves data; ``tools/rfprobe.py`` does the analysis on the host.

- All chips: tune through the library's frequency plan or program the PLL directly, dump raw
  captures, read the analog I2C registers.
- ESP32-S3: also loop a tone.
- ESP32-C5: also the diagnostic-bus ring and the transmit paths.
- ESP32-S31: also the gapless ring and the transmit paths.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Chip
     - Boards
   * - ESP32-C6
     - XIAO ESP32C6
   * - ESP32-C5
     - Waveshare ESP32-C5-Zero
   * - ESP32-S3
     - XIAO ESP32S3, or a generic ESP32-S3 board
   * - ESP32-S31
     - ESP32-S31-Function-CoreBoard-1 (also inside `multiapp <../../../apps/multiapp/README.rst>`__ there),
       the VIEWE display board

- Every filter is open at boot (receive and, on the S3, transmit low-pass code 0).
- Two-board measurements need the boards' RF ports joined, as for ``tests/regression/lo_tuning``,
  which runs this app (`Testing <../../../doc/dev/testing.md>`__).

Build and flash
***************

.. code-block:: console

   # ESP32-C6: console on USB-Serial-JTAG
   west build -d build/rfprobe-c6 -b xiao_esp32c6/esp32c6/hpcore esp-sdr-zephyr/tests/bench/rfprobe
   west flash -d build/rfprobe-c6

   # ESP32-C5 (Waveshare ESP32-C5-Zero): console on USB-Serial-JTAG, with ESP_SDR_DIAG and
   # ESP_SDR_REPLAY (boards/waveshare_esp32c5_zero_hpcore.conf)
   west build -d build/rfprobe-c5 -b waveshare_esp32c5_zero/esp32c5/hpcore esp-sdr-zephyr/tests/bench/rfprobe
   west flash -d build/rfprobe-c5

   # ESP32-S3: CDC-ACM shell and DFU through MCUboot, like the other S3 apps
   west build -d build/rfprobe-s3 --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/tests/bench/rfprobe
   west flash -d build/rfprobe-s3    # first install; later: west dfu -d build/rfprobe-s3

   # ESP32-S31 (the CoreBoard's shell is on USB-Serial-JTAG, the VIEWE board's on its UART): MCUboot, too
   west build -d build/rfprobe-s31 --sysbuild -b esp32s31_function_coreboard/esp32s31/hpcore esp-sdr-zephyr/tests/bench/rfprobe
   west flash -d build/rfprobe-s31

ESP32-S31
=========

The image boots through MCUboot, and ``west flash`` writes both
(`Flash layout <../../../doc/dev/flash-layout.md>`__). The image has no software reset: a fatal
error halts. The storage partition holds the calibration of ``probe cal``; after an update from
v0.4.0-rc1, run ``probe cal`` again. The layout, the key and the reset are in the
`rfprobe reference <../../../doc/apps/rfprobe/index.md>`__.

ESP32-S3
========

- The S3 build runs on one core without PSRAM; its USB product string is ``ESP-SDR probe``.
- A generic ESP32-S3 board takes the same build with ``-b esp32s3_devkitc/esp32s3/procpu``.
- The board's first install goes through esptool on the USB-Serial-JTAG port
  (`Build and flash <../../../doc/apps/build-and-flash.md>`__, "Recovery with esptool").
- ``west dfu`` works from a clean boot. After a shell session the probe's USB device stops
  answering string descriptor reads: dfu-util then cannot match the serial and the update fails
  with "no DFU mode".
- So reset the board first (a board's UART bridge does it through RTS).

Usage
*****

Host tool
=========

``tools/rfprobe.py`` (pyserial, numpy) talks to the shells.

- A USB-Serial-JTAG port (the C6) is reset cleanly on open: DTR and RTS low, then a pulse on RTS
  alone. A default open can leave the chip in the ROM bootloader, silent.
- The S3's CDC-ACM port is opened without a reset.

.. code-block:: console

   C6=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_<MAC>-if00
   S3=/dev/serial/by-id/usb-Zephyr_Project_ESP-SDR_probe_<serial>-if00

   # tones at LO pairs: each LO, and 10 MHz apart both ways round
   tools/rfprobe.py sweep --tx $S3 --rx $C6 --range 1800:2800:10 --out sweep.jsonl
   tools/rfprobe.py summarize sweep.jsonl

   # the same with the PLLs programmed directly, divider on (base below 2210 MHz)
   tools/rfprobe.py raw --tx $S3 --rx $C6 --base 1900 --range 2280:2100:10

   # capacitor code and VCO window comparator per PLL frequency
   tools/rfprobe.py pll --port $C6 --freqs 2100:2200:2,2412,2800:2920:4

   # analog registers before and after something, and what changed
   tools/rfprobe.py dump --port $C6 --out before.json
   tools/rfprobe.py dump --port $C6 --out after.json
   tools/rfprobe.py diff before.json after.json

   # receive level with nothing transmitted
   tools/rfprobe.py floor --port $C6 --freqs 2412,2413,1900

When a sweep passes a pair, and why it also tests cross pairs, is in `Testing <../../../doc/dev/testing.md>`__ (``lo_tuning``).

Shell
=====

Every argument and the notes per command are on the page
`Shell command details <../../../doc/apps/rfprobe/commands.md>`__.

Tuning, filters and gain
------------------------

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``probe f <MHz>``
     - tune through the library's plan; prints the return of ``esp_sdr_set_freq()``
   * - ``probe raw <PLL MHz> [kHz]``
     - program the PLL directly and stop retuning around captures and transmissions
   * - ``probe lpf <rx> [txa [txb]]``
     - low-pass codes, -1 the PHY's, 0 the widest
   * - ``probe cbw <0..2>``
     - the PHY's channel bandwidth mode, applied by retuning: 0 20 MHz, 2 40 MHz
   * - ``probe gain <rx|-1> [tx]``
     - fixed receive gain index or AGC; transmit step (S3)

Tone, captures and registers
----------------------------

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``probe tone on <Hz> [amp] [rate 0|1]``
     - S3: loop a tone at the LO + Hz, gapless, until ``probe tone off``
   * - ``probe tone off``
     - stop the tone
   * - ``probe rx [n] [rate 0..6]``
     - one capture, printed as base64 lines of the raw little-endian words, then ``end``
   * - ``probe dump <block> [regs]``
     - analog I2C registers 0..regs-1 of one block (read only)

Benches
-------

The I2S divider bench and the DMA benches (ESP32-S3), the crystal calibration, the ESP32-S31 ring
and the ESP32-C5 diagnostic-bus ring are on the page
`Shell benches <../../../doc/apps/rfprobe/benches.md>`__.

Transmit (ESP32-C5, ESP32-S31)
------------------------------

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``probe tx replay <Hz> [amp] [rate 0|1|2] [passes] [n] [power] [extra] [scale]``
     - a whole-cycle tone played by the DAC reader; passes 0 loops until ``probe tx stop``
   * - ``probe tx rearm <ms>``
     - restart the finite loop transmit back to back for ms (restart hole)
   * - ``probe tx dc <rate> <Hz> [ms] [amp] [interp] [power]``
     - the paced TX DC path fed from a tone table on the chip: rate kept, lateness
   * - ``probe tx dcraw <rate> <Hz> [ms] [amp]``
     - the TX DC register from a tight loop: the path's rate ceiling
   * - ``probe tx carrier <i> <q> [rx]``
     - a constant TX DC value until ``probe tx stop``
   * - ``probe tx cost <reg> [n]``
     - CPU cycles per store and load of a register, the paced loop's parts
   * - ``probe tx gap <reg|0> <ms> [chain] [iram]``
     - the longest gaps between cycle-counter reads in a loop storing to a register
   * - ``probe tx stop``
     - stop a loop transmit, carrier or painting

Waterfall painting
------------------

The C5 and the S31 paint an image into a receiver's waterfall through the transmitter:

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``probe tx paint size <w> <h>``
     - a blank image for a receiver's waterfall, up to 256 x 128
   * - ``probe tx paint row <r> <hex>``
     - row r's pixels as hex digits, the leftmost in the most significant bit
   * - ``probe tx paint run <row ms> [amp] [rate 0|1|2] [n] [scale] [gap ms]``
     - play the image until ``probe tx stop``: a row at a time, the bottom row first
   * - ``probe tx paint state``
     - rows played, the longest row change (transmitter off meanwhile)

Sleep (ESP32-C6)
----------------

``probe sleep <ms>`` puts the C6 into deep sleep with a timer wakeup (USB drops meanwhile).

Output format
*************

``probe rx`` prints one capture as base64 lines of the raw little-endian words, then ``end``.
``tools/rfprobe.py`` decodes them on the host; ``sweep`` writes its results to the ``--out`` file,
and ``summarize`` reads that file.

Results
*******

The probe found these (the tuning ranges are on `Tuning <../../../doc/radio/tuning.md>`__):

- The LO range on air: ESP32-S3 1817 to 2793 MHz, ESP32-C6 1774 to at least 2856 MHz (M).
- Receive level with nothing transmitted, on a clean C6 at gain 40: rms about 2 (M).
- The VCO window comparator and the fractional-N divider words are on the register pages
  (`ESP32-S3 <../../../doc/dev/registers-esp32s3.md>`__, `ESP32-C6 <../../../doc/dev/registers-esp32c6.md>`__).
- The C6's stale modem state is in the `chip notes <../../../doc/dev/chips.md>`__.

Limitations
***********

The ESP32-C5-Zero has no SRAM for the calibration's work memory or the settings volume: no
``probe cal lte`` there, and ``probe cal set`` holds for the session.

See also
********

- `Tuning <../../../doc/radio/tuning.md>`__: the PLL, the divider and the LO range this app measures.
- `Crystal calibration <../../../doc/radio/crystal-calibration.md>`__: the LTE measurement behind
  ``probe cal``.
- `Testing <../../../doc/dev/testing.md>`__: the ``lo_tuning`` regression test.
- `Shell command details <../../../doc/apps/rfprobe/commands.md>`__: every argument and note of the
  tables above.
- `Build and flash <../../../doc/apps/build-and-flash.md>`__: DFU updates and recovery.

.. nav-start

Previous: `Capture sample internals <../../../doc/apps/capture-internals.md>`__ · Up: `Apps <../../../doc/apps/index.md>`__ · Next: `rfprobe reference <../../../doc/apps/rfprobe/index.md>`__

.. nav-end
