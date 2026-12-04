.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_lora:

####
lora
####

.. nav-start

Previous: `Design history <../../doc/apps/chancap/design-history.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `usb_bulk_iq <../../samples/usb_bulk_iq/README.rst>`__

.. nav-end

The SX1280 on the LILYGO T3-S3 SX1280 PA as a reference 2.4 GHz LoRa transmitter, recorded by
the ESP32-S3's own Wi-Fi receiver (the ``esp-sdr`` gapless ring at 2 or 4 MS/s). The captures are
the input of the software modem in ``tools/lora_ref.py``.

Two boards, one source: the T3-S3 (``t3_s3_sx1280pa/esp32s3/procpu``) has the SX1280 (shell
``slora sx ...``) and can also record; a XIAO ESP32S3 (``xiao_esp32s3/esp32s3/procpu``, 8 MB octal
PSRAM, U.FL antenna port) has no SX1280 and is the receiver of the bench (RF switch load port 5
behind 30 dB, the T3-S3's SX1280 on DUT port 6). An ESP32-S3-DevKitC N16R8
(``esp32s3_devkitc/esp32s3/procpu``) builds the same receiver. The SX1280 code sits under
``DT_HAS_ALIAS(lora0)``; the ring, the capture and the dump build on any ESP32-S3. The DevKitC
takes ``boards/esp32s3_devkitc_procpu.overlay`` (PSRAM size) and ``.conf`` (octal PSRAM, 6 MiB
capture buffer, 4 MS/s ``s16`` by default); the XIAO takes the same ``.conf`` settings in
``boards/xiao_esp32s3_procpu.conf`` (its board devicetree already sizes the PSRAM). The CDC shell devicetree is
``socs/esp32s3_procpu.overlay`` for every S3 board. A ring run that ends at its radio window
(``ESP_SDR_RING_WINDOW``, return 0) or is refused (``-EBUSY``) ends the capture with
``-ECANCELED`` or ``-EBUSY`` and a message; neither is retried.

The S3 never transmits here: ``CONFIG_ESP_SDR_TX`` stays off and nothing calls a transmit
function. The SX1280 sends only when a shell command says so, at the power fixed by
``CONFIG_APP_SX_POWER_DBM`` (default -18 dBm, no shell argument sets it; the board's devicetree
clamps to 3 dBm, the external PA's rated input).

Building and flashing
*********************

.. code-block:: console

   west build --sysbuild -b t3_s3_sx1280pa/esp32s3/procpu esp-sdr-zephyr/apps/lora
   west flash                    # first install; later: west dfu -s <usb serial>

The shell is a CDC-ACM port on the USB OTG port (``ESP-SDR LoRa``), with MCUboot and DFU as the
other S3 apps. Zephyr's own ``lora`` shell is left out: its tx-power
argument would set the drive.

Shell
*****

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``slora sx <MHz> <bw> <sf> <cr>``
     - configure the SX1280: 2400 to 2500 MHz (up to three decimals), bandwidth 203, 406, 812 or
       1625 kHz, SF 5 to 12, coding rate 1 to 4 (4/5 to 4/8)
   * - ``slora sx ext <implicit> <len> <crc> <iq> <sync>``
     - implicit header (0 or 1) and its payload length, CRC (0 or 1), inverted I/Q (0 or 1), the
       16 bit sync word (default 0x1424)
   * - ``slora sx send <hex>``
     - one packet, up to 120 bytes
   * - ``slora sx sendn <n> <len> <gap_ms>``
     - ``n`` (up to 1000) packets of ``len`` bytes: a big endian count, then 2, 3, 4, ...
   * - ``slora sx show``, ``slora show``
     - settings as ``key=value`` lines (``sx:``, ``rx:``), which the host tool reads back
   * - ``slora tune <MHz> [gain|auto]``
     - S3 receiver center and gain index (default ``CONFIG_APP_RX_GAIN``, clamped to the table).
       The LO sits 4 MHz below the center (the ring's fs/4 mix)
   * - ``slora level``
     - 16 bursts of 16380 raw samples at 16 MS/s: mean (DC removed) and peak power in dBFS (0 dBFS
       is a full scale complex tone), max ``|I|``, ``|Q|`` of the 10 bit samples, ``clip=1`` at 511 or more.
       Wideband: the whole front end, not just the channel
   * - ``slora fmt <s16|s8> [4|2]``
     - capture format (int16 or int8 pairs) and rate (4 or 2 MS/s, pairs averaged)
   * - ``slora cap <ms> [send <hex>]``
     - gapless capture; with ``send``, the SX1280 sends ``CONFIG_APP_CAP_TX_DELAY_MS`` (5 ms) after
       the first sample, from CPU 0 while the ring runs on CPU 1
   * - ``slora dump``
     - the last capture as one raw frame (below)
   * - ``slora mem``, ``slora crash``
     - heap and PSRAM use, reset cause and last crash

``slora sx <MHz> ...`` has subcommands (``ext``, ``send``, ``sendn``, ``show``) next to its own
arguments. A ``cap`` or ``level`` brings the PHY up on first use (at ``CONFIG_APP_RX_FREQ_MHZ``);
nothing transmits at boot.

The shell takes lines of up to 255 characters and has a 512 byte receive ring. The host tool still sends
one short line at a time and checks the echo.

Capture
*******

The ring runs on CPU 1 (decimation by 4 with the -fs/4 mix, every fourth pair; the sums of
four with ``CONFIG_APP_RING_SUMS``), 2048 pair units, and stages its output in SRAM bank 2
(``esp_sdr_ring_stage.h``): 16240 samples, 4.06 ms at 4 MS/s, touched from IRAM only. The shell
thread, pinned to CPU 0, copies the stage into the PSRAM buffer. A hole in the stream (a restarted
ring, a lapped reader) is counted and its place noted (``gaps``, ``first_gap``).

.. list-table::
   :header-rows: 1

   * - Format
     - Rate
     - PSRAM write
     - 1536 KiB hold
   * - ``s16``
     - 4 MS/s
     - 16 MB/s
     - 98 ms
   * - ``s8``
     - 4 MS/s
     - 8 MB/s
     - 197 ms
   * - ``s16`` (default)
     - 2 MS/s
     - 8 MB/s
     - 197 ms
   * - ``s8``
     - 2 MS/s
     - 4 MB/s
     - 393 ms

The XIAO's 8 MB octal PSRAM records ``s16`` at 4 MS/s gapless (160 ms, 2026-12-04); the DevKitC's
is untested there.
Measured on the T3-S3 (PSRAM at 40 MHz, quad): ``s16`` at 4 MS/s (16 MB/s) loses about half of the
samples. ``s16`` at 2 MS/s and ``s8`` at 4 MS/s were gapless in the first captures, and
``lora_cap.py`` defaults to 2 MS/s ``s16``. Whether 80 MHz PSRAM (Kconfig ``SPIRAM_SPEED_80M``)
would take 16 MB/s is not tried. The stage's 4 ms are the slack; the run reports ``lapped``,
``bad`` and ``gaps`` when the copy falls behind. Use ``slora fmt s8`` or ``slora fmt s16 2`` then.

Memory
******

DevKitC: 8 MiB octal, ``APP_CAP_KB`` 6144 (``.ext_ram`` bss ends at 0x3c640000, heap at 0x3c650000;
ext_dram_seg 6464 KB with the 256 KiB the linker keeps below it), 384 ms of ``s16`` at 4 MS/s.
Both builds (2026-12-04): DRAM image end 0x3fca7d50 (T3-S3) and 0x3fca7c48 (DevKitC), below
0x3fcb0000, dram0_0_seg 34 %. T3-S3: PSRAM, 2 MiB (2097152 bytes), quad. ``APP_CAP_KB`` 1536 KiB (1572864 bytes) as a static array
(``.ext_ram.bss``) and ``ESP_SPIRAM_HEAP_SIZE`` 64 KiB (the default 1 MiB would not fit next to
it; nothing allocates from it): 458752 bytes left. A build assertion keeps both under the size
less 16 KiB; ``slora mem`` prints the real ``.ext_ram`` sizes. The Kconfig range (to 7600 KiB, for the DevKitC)
is the most the budget allows.

Internal RAM (the image ends at 0x3fca7d50 on the T3-S3, 0x3fca7c48 on the DevKitC): three 64 KiB dump memory banks,
bank 2 as the stage, so the DRAM image has to end below 0x3fcb0000. In it: the 16128 byte heap
(copied from wpan, to trim after ``slora mem``), shell 3072, logging 1536, main 1536, USB 2048,
DWC2 1280, CDC-ACM 1024, ISR 1024 and idle 512 per CPU, the shell's 512 and 1024 byte rings,
about 31 KiB of what is named; the ring and send thread stacks (2 x 2048) go above the banks
(``ESP_SDR_HIGH``). There is no network stack, which wpan has.

Dump frame
**********

Little endian, after the line ``dump: bytes=<n>`` and before ``dump: end``:

.. list-table::
   :header-rows: 1

   * - Offset
     - Field
   * - 0
     - magic ``LCAP``
   * - 4, 6
     - version (1), header length (44), u16
   * - 8, 12
     - data bytes, samples, u32
   * - 16, 20
     - sample rate in Hz, center in kHz, u32
   * - 24
     - gain index, i16 (-1 auto)
   * - 26, 27
     - format (0 ``s16``, 1 ``s8``), flags (bit 0: gaps), u8
   * - 28, 32
     - gap count, first gap's sample index (0xffffffff: none), u32
   * - 36, 40
     - CRC-32 (zlib) of the data, of bytes 0 to 39, u32

Data: I, Q pairs. ``s16`` is in the ring's box4 counts (full scale 8192).

Host tool
*********

``tools/lora_cap.py`` (pyserial) drives the shell without resetting the board and sends one short
line at a time, checking each echo. Whatever transmits first reads ``slora show`` back and aborts
on any difference or on a power above ``--max-power``.

.. code-block:: console

   tools/lora_cap.py level --tune 2425
   tools/lora_cap.py cap --sx 2425 812 7 1 --hex 0102030405 --ms 60 --out run1 --decode
   tools/lora_cap.py decode run1.json --cfo-ppm 52.7

Two boards, the T3-S3 sending and the DevKitC recording (``--switch`` is the C5 coordinator's
MicroPython REPL, opened with DTR and RTS low; it selects ``rfswitch.select(dut="lora", load=5)``
and reads the path back, expecting (6, 5)):

.. code-block:: console

   tools/lora_cap.py --tx-port /dev/ttyACM_T3 --rx-port /dev/ttyACM_DEVKIT --switch /dev/ttyACM_C5 \
       cap --sx 2475 812 7 1 --hex 0102030405 --ms 100 --out run2 --decode

The receiver is armed for ``--ms``, the SX1280 sends ``--tx-delay`` ms (default 30) later, then the
report and dump come from the receiver. The power guard of the single-board mode applies.

It writes ``run1.cs16`` (int16 I/Q, ``s8`` scaled by 64) and ``run1.json``; ``--decode`` calls
``lora_ref.py``. Host tests: ``tests/host/test_lora_cap.py`` (with five real recordings in
``tests/host/data/lora``) and ``tests/host/test_lora_ref.py``.

Quirks of the SX1280 air interface
**********************************

Measured on 38 recordings of this board (T3-S3, -18 dBm, 2475 MHz, 2026-11-24): SF 5 to 12,
bandwidth 203 to 1625 kHz, coding rate 4/5 and 4/8, 16 byte payload 0x30 to 0x3f, explicit
header, CRC on, sync word 0x12, preamble 12.

* **I/Q sense.** The SX1280 setting ``iq=0`` ("standard", register 0x40) sends *falling* chirps in
  the S3's baseband, which ``lora_ref.py`` calls ``iq_inverted=True``. ``iq=1`` ("inverted")
  sends rising ones, which is standard LoRa (``iq_inverted=False``). ``lora_cap.py`` passes
  ``iq_inverted = not iq`` and keeps the fallback that tries both senses.
* **SF5 and SF6.** The first interleaver block is at full rate (SF words, not SF-2), and two
  extra symbols sit between the 2.25 symbol SFD and the payload (12 of 12 recordings decode with
  exactly that, 0 of 12 with any other combination). Their content is not known: the modulator
  sends upchirps of value 0, the demodulator skips them, and the time on air counts them
  (``Quirks.sf56_sfd_gap``, default 2).
* **Carrier offset.** The S3 sees the SX1280 about 52.7 ppm low at every frequency from 2405 to
  2480 MHz (about -130 kHz at 2475 MHz; which chip is off is not known). The receiver reaches
  only +-BW/4. The default path (no option) decodes 21 of 38 recordings; the 17 that fail are
  BW 203 and 406 kHz (and SF10 at 406). ``--cfo-ppm 52.7`` (or ``--cfo -130400``) gives 38 of 38,
  and so does ``--cfo-search 150000``, which needs no prior knowledge: it tries offsets spaced
  BW/4 around 0 until a frame decodes with header and CRC, and is slower. ``--cfo-ppm`` defaults
  to 0, so nothing is assumed about a link unless asked. False alarms: every hypothesis (7 at
  BW 203 kHz, 3 from 406 kHz up) and every I/Q sense is another draw for a false header. With a
  CRC the stop test is the 5 bit header checksum plus the 16 bit CRC, and 40 noise captures
  each for SF7 and SF9 at BW 203 and SF7 at BW 812 gave 0 false headers, with and without the
  search (a small sample, not a rate). A packet without CRC has only the header checksum.
* **Not covered** by these recordings: implicit header, CRC off, other sync words, long
  interleaving, and SF10 to 12 at narrow bandwidth (SF12 only at BW 1625 kHz, with gaps in
  that recording).

.. nav-start

Previous: `Design history <../../doc/apps/chancap/design-history.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `usb_bulk_iq <../../samples/usb_bulk_iq/README.rst>`__

.. nav-end
