.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_lora:

####
lora
####

.. nav-start

Previous: `Design history <../../doc/apps/chancap/design-history.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `lora internals <../../doc/apps/lora-internals.md>`__

.. nav-end

The SX1280 on the LILYGO T3-S3 SX1280 PA is a reference 2.4 GHz LoRa transmitter. The ESP32-S3's
own Wi-Fi receiver records it (the ``esp-sdr`` gapless ring at 2 or 4 MS/s). The captures are the
input of the software modem in ``tools/lora_ref.py``.

Overview
********

- The T3-S3 has the SX1280 (shell ``slora sx ...``) and can also record.
- A XIAO ESP32S3 has no SX1280. It is the receiver of the bench.
- An ESP32-S3-DevKitC N16R8 builds the same receiver.
- On the XIAO a live soft LoRa receiver decodes frames from the ring's output (`Live receive`_).
- The S3 transmits only with ``CONFIG_APP_LORA_TX`` (DevKitC, not XIAO or T3-S3), at gain step 0.
- The SX1280 sends only when a shell command says so.
- Its power is fixed by ``CONFIG_APP_SX_POWER_DBM`` (default -18 dBm); no shell argument sets it.
- The board's devicetree clamps the power to 3 dBm, the external PA's rated input.

Mechanisms, memory use and the bench setups are in `lora internals <../../doc/apps/lora-internals.md>`__.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board
     - Target
     - Role
   * - LILYGO T3-S3 SX1280 PA
     - ``t3_s3_sx1280pa/esp32s3/procpu``
     - SX1280 sender; also records
   * - Seeed XIAO ESP32S3
     - ``xiao_esp32s3/esp32s3/procpu``
     - 8 MB octal PSRAM, U.FL antenna port; receiver of the bench
   * - ESP32-S3-DevKitC N16R8
     - ``esp32s3_devkitc/esp32s3/procpu``
     - builds the same receiver

The SX1280 code is built only where the board has the ``lora0`` alias; the ring, the capture and
the dump build on any ESP32-S3. The board files are in
`lora internals <../../doc/apps/lora-internals.md#boards-and-build-options>`__.

Build and flash
***************

.. code-block:: console

   west build --sysbuild -b t3_s3_sx1280pa/esp32s3/procpu esp-sdr-zephyr/apps/lora
   west flash                    # first install; later: west dfu -s <usb serial>

The shell is a CDC-ACM port on the USB OTG port (``ESP-SDR LoRa``), with MCUboot and DFU as the
other S3 apps. Zephyr's own ``lora`` shell is left out: its tx-power
argument would set the drive.

Usage
*****

Shell
=====

.. list-table::
   :header-rows: 1

   * - Command
     - Effect
   * - ``slora sx <MHz> <bw> <sf> <cr>``
     - configure the SX1280 (ranges below)
   * - ``slora sx ext <implicit> <len> <crc> <iq> <sync>``
     - implicit header (0 or 1) and its length, CRC (0 or 1), inverted I/Q (0 or 1), 16 bit sync word
   * - ``slora sx send <hex>``
     - one packet, up to 120 bytes
   * - ``slora sx sendn <n> <len> <gap_ms>``
     - ``n`` (up to 1000) packets of ``len`` bytes: a big endian count, then 2, 3, 4, ...
   * - ``slora sx rx <n> <timeout_ms>``
     - receive only, never transmits (output format below)
   * - ``slora sx show``, ``slora show``
     - settings as ``key=value`` lines (``sx:``, ``rx:``), which the host tool reads back
   * - ``slora tune <MHz> [gain|auto]``
     - S3 receiver center and gain index (default ``CONFIG_APP_RX_GAIN``); the LO sits 4 MHz below
   * - ``slora level``
     - wideband level of the whole front end: mean and peak power in dBFS, max ``|I|``, ``|Q|``, clip
   * - ``slora fmt <s16|s8> [4|2]``
     - capture format (int16 or int8 pairs) and rate (4 or 2 MS/s, pairs averaged)
   * - ``slora cap <ms> [send <hex>]``
     - gapless capture; with ``send``, the SX1280 sends 5 ms after the first sample
   * - ``slora dump``
     - the last capture as one raw frame (`Output format`_)
   * - ``slora mem``, ``slora crash``
     - heap and PSRAM use, reset cause and last crash
   * - ``slora rx start <sf> <bw> [cr] [--fs 2|4] [--gain q8|auto] [--cfo hz] [--sync 0x12] [--inv 0|1] [--fe 0|1] [--dec 0|2]``
     - live soft LoRa receiver (``CONFIG_APP_LORA_RX``, XIAO only); ``slora rx stop`` ends it
   * - ``slora tx cfg|opt|show|send|sendn|bench``
     - the S3 transmits LoRa frames (``CONFIG_APP_LORA_TX``, `S3 transmitter`_)
   * - ``slora cal show|run <n> <timeout_s>|set <ppb>|clear``
     - the S3's crystal correction in ppb; ``run`` needs ``slora rx``
   * - ``slora stats``, ``slora frames [n]``, ``slora trace [on|off|clear|n]``
     - counters; print and drop up to n queued frames; event trace (off by default)

- ``slora sx`` takes 2400 to 2500 MHz with up to three decimals.
- ``slora sx rx`` receives up to ``n`` frames or until ``timeout_ms`` has passed.
  It uses the ``sx`` and ``sx ext`` settings.
  A frame prints ``SXRX <idx> len=<n> crc=<ok|bad> rssi=<dBm> snr=<dB> data=<hex>``. After a good
  one ``SXFEI seq=<idx> hz=<error>`` gives its frequency error. The end prints ``SXRX done rx=<k> crc_bad=<m> hdr_bad=<h> timeout=<0|1>``.
- The bandwidth is 203, 406, 812 or 1625 kHz, SF is 5 to 12 and the coding rate is 1 to 4 (4/5 to 4/8).
- A ``cap`` or ``level`` brings the PHY up on first use; nothing transmits at boot.
- The S3's crystal correction (ppb) moves the whole carrier; each board starts with a measured one.
  ``slora cal run`` or ``lora_cap.py txcal --store`` stores a better one (both replace any temperature model). For ``store failed`` see the `recovery <../../doc/apps/lora-internals.md#crystal-correction>`__.
- The shell takes lines of up to 255 characters; the host tool sends one short line at a time and checks the echo.

S3 transmitter
==============

``CONFIG_APP_LORA_TX`` is on in the DevKitC build. It renders frames with ``lib/lora`` into the
gapless ring at 5 MS/s. The channel sits 1 to 2 MHz above the LO, which is floor(MHz) - 1.

- ``slora tx cfg <MHz> <sf> <bw 203|406|812|1625> <cr>`` sets channel, SF, bandwidth, coding rate
  (defaults 2475 MHz, SF7, 812, 4/5). It refuses channels outside 2400 to 2483.5 MHz and a band
  that reaches 0.45 of 5 MS/s: BW 1625 needs the channel less than 0.43 MHz above a whole MHz.
- ``slora tx opt <gain> <inv 0|1> <cfo_hz> <sync> <amp>`` sets the gain step, the mirrored spectrum, the carrier
  offset, the sync word byte and the DAC peak. ``inv`` 0 is rising chirps with I + jQ turning CCW, above the LO.
  ``sync`` defaults to 0x12. ``amp``, 1 to 511 (default 100), times 64 is the int16 peak rendered; the DAC keeps the
  top 10 bits.
- ``slora tx show`` prints all settings, with LO, IF, rate and the gain limit. ``slora tx bench`` prints cycles per
  sample of one second of rendering (no RF).
- ``slora tx send <hex>`` sends one frame of up to 120 bytes. ``slora tx sendn <n> <len> <gap_ms>`` sends ``n``
  frames (up to 1000), byte 0 the sequence number, the rest ``k``.
- Each frame prints ``TX <seq> ok samples=<k> late=<u> drop=<d> pre=<0|1>``, and ``sendn`` ends with a ``TXN`` line.
  ``late`` counts blocks the ring ran dry or the DAC restarted. ``pre=1``: rendered before the radio came on.
- ``tx`` refuses while ``slora rx`` runs; ``slora rx start`` refuses while a frame goes out.

Safety: ``CONFIG_APP_LORA_TX_GAIN_MAX`` (default 0, the weakest step) is a hard limit. ``opt``
and every frame refuse a higher step; each frame sets the step, reads it back and again once the
stream runs. Each frame is one transmission (zeros, frame, zeros, stop): between frames the S3
receives again, its LO restored. Use a dummy load or an attenuator on the bench.

Capture
=======

- ``slora cap`` records gapless: the ring runs on CPU 1, the shell thread on CPU 0 copies its
  output into PSRAM.
- A hole in the stream is counted and its place noted (``gaps``, ``first_gap``).
- Format and rate set the PSRAM write rate and so how long a capture lasts (`Results`_).
- When the copy falls behind, the run reports ``lapped``, ``bad`` and ``gaps``. Use
  ``slora fmt s8`` or ``slora fmt s16 2`` then.

Live receive
============

The XIAO build runs the portable receiver ``lib/lora`` on the ring's output. One PHY thread on
CPU 0 feeds it, and frames go to a queue of 128 (``slora frames`` empties it; a full queue drops
its oldest). A ``cap`` or ``level`` is refused while the receiver runs.

.. code-block:: console

   slora tune 2450 8
   slora rx start 7 812 --fs 2
   rx: running sf=7 bw_hz=812500 fs=2000000 gain_q8=2987 auto=1 rms_in_x10=1031 mem=19534 in=int cfo=0 sync=0x12 inv=1
   slora frames
   RX n=0 len=16 crc=1 sf=7 cr=1 cfo=-12 snr=11.8 data=00000203...
   slora stats
   slora rx stop

- The defaults are the bench's: 4 MS/s, automatic gain, no carrier offset prior (``--cfo``), sync
  byte 0x12 and inverted I/Q.
- The coding rate argument is accepted and ignored: the explicit header carries it.
- BW 1625 needs 4 MS/s, and at 4 MS/s it needs both CPUs.
- ``slora bench`` and ``slora pietest`` time and check the receiver; the options, the vector
  kernels, the memory pools and the real-time rules are in
  `lora internals <../../doc/apps/lora-internals.md#live-receive>`__.

Packet error rate
=================

``tools/lora_cap.py per`` measures the packet error rate with the T3-S3 as sender. The settings are
read back and the power is guarded, as for ``cap``:

.. code-block:: console

   tools/lora_cap.py --tx-port /dev/ttyACM_T3 --rx-port /dev/ttyACM_XIAO --switch /dev/ttyACM_C5 \
       per --sf 7 --bw 812 --n 50 --len 16
   tools/lora_cap.py --tx-port ... --rx-port ... --switch ... per --matrix --csv per.csv

``--matrix`` runs a list of SF and bandwidth pairs. The row and CSV columns are in
`lora internals <../../doc/apps/lora-internals.md#packet-error-rate>`__.

Host tool
=========

``tools/lora_cap.py`` (pyserial) drives the shell without resetting the board. Whatever transmits
first reads ``slora show`` back and aborts on any difference or on a power above ``--max-power``.

.. code-block:: console

   tools/lora_cap.py level --tune 2425
   tools/lora_cap.py cap --sx 2425 812 7 1 --hex 0102030405 --ms 60 --out run1 --decode
   tools/lora_cap.py decode run1.json --cfo-ppm 52.7

- It writes ``run1.cs16`` and ``run1.json``. ``--decode`` calls ``lora_ref.py``.
- With two boards, ``--tx-port`` and ``--rx-port`` name them and ``--switch`` selects the RF path
  (`lora internals <../../doc/apps/lora-internals.md#host-tool>`__).
- Host tests: ``tests/host/test_lora_cap.py`` and ``tests/host/test_lora_ref.py``.

Output format
*************

``slora dump`` prints the last capture as one raw frame, after the line ``dump: bytes=<n>`` and
before ``dump: end``. It is little endian: a 44 byte header, then I/Q pairs.

- The header holds the magic ``LCAP``, the sample rate and center, the gain index, the format, the
  gap count and a CRC-32.
- ``s16`` data is in the ring's box4 counts, full scale 8192.
- The field layout is in `lora internals <../../doc/apps/lora-internals.md#dump-frame>`__.

Results
*******

Capture rates
=============

The PSRAM write rate of a capture, derived (D) from format and rate:

.. list-table::
   :header-rows: 1

   * - Format
     - Rate
     - PSRAM write rate
     - Grade
   * - ``s16``
     - 4 MS/s
     - 16 MB/s
     - D
   * - ``s8``
     - 4 MS/s
     - 8 MB/s
     - D
   * - ``s16`` (default)
     - 2 MS/s
     - 8 MB/s
     - D
   * - ``s8``
     - 2 MS/s
     - 4 MB/s
     - D

- The XIAO's 8 MB octal PSRAM records ``s16`` at 4 MS/s gapless (M); the DevKitC's is not measured.
- The T3-S3 has quad PSRAM at 40 MHz: ``s16`` at 4 MS/s loses about half of the samples there (M).
- There ``s16`` at 2 MS/s and ``s8`` at 4 MS/s were gapless in the first captures (M).
  Whether 80 MHz PSRAM would take 16 MB/s is not measured.
- ``lora_cap.py`` defaults to 2 MS/s ``s16``. Times, memory use and dates:
  `lora internals <../../doc/apps/lora-internals.md#capture-path>`__.

SX1280 quirks
=============

Each value was measured (M) on 38 recordings of the T3-S3 at -18 dBm and 2475 MHz. They cover
SF 5 to 12 and bandwidth 203 to 1625 kHz, as logged in
`lora internals <../../doc/apps/lora-internals.md#quirks-of-the-sx1280-air-interface>`__:

- ``iq=0`` sends falling chirps in the S3's baseband, ``iq=1`` rising ones (M).
- At SF5 and SF6 two extra symbols sit between the SFD and the payload (M).
- The S3 sees the SX1280 about 52.7 ppm low at every frequency from 2405 to 2480 MHz (M).
- The default path decodes 21 of 38 recordings; ``--cfo-ppm 52.7`` decodes 38 of 38 (M).
- ``--cfo-search 150000`` also decodes 38 of 38, needs no prior knowledge and is slower (M).

Limitations
***********

- The recordings do not cover implicit header, CRC off, other sync words, long interleaving, or
  SF10 to 12 at narrow bandwidth. SF12 was recorded only at BW 1625 kHz, with gaps.
- Real time is not guaranteed in live receive. When the PHY falls behind, the stage is lapped; the
  receiver counts it, restarts its stream and carries on.
- ``--cfo-ppm`` defaults to 0: nothing is assumed about a link unless asked.
- The receiver reaches only a carrier offset of +-BW/4.
- Which chip is off by 52.7 ppm is not known.

See also
********

- `lora internals <../../doc/apps/lora-internals.md>`__: boards, memory, receiver options and quirks in detail.
- `Gapless receive <../../doc/samples/rings.md>`__: the ring behind the captures.

.. nav-start

Previous: `Design history <../../doc/apps/chancap/design-history.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `lora internals <../../doc/apps/lora-internals.md>`__

.. nav-end
