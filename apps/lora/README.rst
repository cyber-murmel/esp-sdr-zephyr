.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_lora:

####
lora
####

The SX1280 on the LILYGO T3-S3 SX1280 PA as a reference 2.4 GHz LoRa transmitter, recorded by
the ESP32-S3's own Wi-Fi receiver (the ``esp-sdr`` gapless ring at 4 MS/s). The captures are
the input of the software modem in ``tools/lora_ref.py``.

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
     - S3 receiver centre and gain index (default ``CONFIG_APP_RX_GAIN``, clamped to the table).
       The LO sits 4 MHz below the centre (the ring's fs/4 mix)
   * - ``slora level``
     - 16 bursts of 16380 raw samples at 16 MS/s: mean (DC removed) and peak power in dBFS (0 dBFS
       is a full scale complex tone), max |I|,|Q| of the 10 bit samples, ``clip=1`` at 511 or more.
       Wideband: the whole front end, not just the channel
   * - ``slora fmt <s16|s8> [4|2]``
     - capture format (int16 or int8 pairs) and rate (4 or 2 MS/s, pairs averaged)
   * - ``slora cap <ms> [send <hex>]``
     - gapless capture; with ``send``, the SX1280 sends ``CONFIG_APP_CAP_TX_DELAY_MS`` (5 ms) after
       the first sample, from CPU 0 while the ring runs on CPU 1
   * - ``slora dump``
     - the last capture as one binary frame (below)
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
   * - ``s16`` (default)
     - 4 MS/s
     - 16 MB/s
     - 98 ms
   * - ``s8``
     - 4 MS/s
     - 8 MB/s
     - 197 ms
   * - ``s16``
     - 2 MS/s
     - 8 MB/s
     - 197 ms
   * - ``s8``
     - 2 MS/s
     - 4 MB/s
     - 393 ms

Whether quad PSRAM takes 16 MB/s is **not measured**. The S3's quad PSRAM runs at 80 MHz on 4
lines: 40 MB/s at best, less with command overhead. If a cache miss on a store reads the line
before it is written (assumed, not checked), 16 MB/s of data is 32 MB/s of bus traffic, which the
other CPU's code fetches share: too close to hope for margin. 8 MB/s needs 16 MB/s of traffic,
which should do. The stage's 4 ms are the slack; the run reports ``lapped``, ``bad`` and ``gaps``
when the copy falls behind. Try ``slora fmt s8`` or ``slora fmt s16 2`` then.

Memory
******

PSRAM, 2 MiB (2097152 bytes), quad. ``APP_CAP_KB`` 1536 KiB (1572864 bytes) as a static array
(``.ext_ram.bss``) and ``ESP_SPIRAM_HEAP_SIZE`` 64 KiB (the default 1 MiB would not fit next to
it; nothing allocates from it): 458752 bytes left. A build assertion keeps both under the size
less 16 KiB; ``slora mem`` prints the real ``.ext_ram`` sizes. The 1900 KiB of the Kconfig range
is the most the budget allows.

Internal RAM (estimates from the configured sizes, no build yet): three 64 KiB dump banks,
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
     - sample rate in Hz, centre in kHz, u32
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
   tools/lora_cap.py decode run1.json

It writes ``run1.cs16`` (int16 I/Q, ``s8`` scaled by 64) and ``run1.json``; ``--decode`` calls
``lora_ref.py`` (which tries both I/Q senses). Host tests: ``tests/host/test_lora_cap.py``.
