.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_pcap:

####
pcap
####

.. nav-start

Previous: `ubertooth internals: first measurements and other bugs <../../doc/apps/ubertooth-internals-results.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `pcap reference <../../doc/apps/pcap/index.md>`__

.. nav-end

App type: host-assisted (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__); it can also log without a host.

On the WHY2025 badge, the ESP32-P4 demodulates and decodes what its ESP32-C6 radio receives and
sends it to the host over USB as a pcapng stream for Wireshark.
Read it to capture Bluetooth LE and 802.15.4 bursts; you need a WHY2025 badge.

Overview
********

.. hex-ok

- Known protocols arrive as themselves: Bluetooth LE packets and IEEE 802.15.4 frames, with the
  signal's metadata in a comment (`Output format`_).
- Every other burst arrives as a record of its own, with its modulation and parameters, best
  effort.
- The modes survey the band, stream one channel gapless, or follow 802.15.4 (`Modes`_).
- USB carries the pcapng stream on a vendor bulk IN endpoint at high speed and the shell on
  CDC-ACM. DFU goes into MCUboot's secondary slot (``west dfu``).
- The USB IDs are VID 0x2fe3, PID 0x0005, product "ESP-SDR pcap".
- The P4 runs both cores: the channelizer has CPU 1, the reader, USB and the decoders CPU 0. The
  channelizer used half of CPU 1 (M). A second generic analysis worker there takes the rest and
  analyzes twice the bursts (M).

The design and its measurements are in `pcap internals <../../doc/apps/pcap-internals.md>`__.

Hardware
********

The WHY2025 badge: its ESP32-P4 runs this app, its ESP32-C6 is the radio.

The radio
=========

- The C6 runs `osmosdr serial <../osmosdr/doc/serial.rst>`__ over SDIO, its default build on
  the badge (gapless receive in it).
- Its width sorting (``ESDR_GAPLESS_F_WIDE``, the ``--c6-wide`` option) lets the C6 send a short
  record in place of a wide signal's samples.
- The image carries that C6 image (``CONFIG_ESDR_C6_IMAGE``).
- ``radio_init`` checks the C6's flash by MD5 and writes the image on a mismatch before it starts
  the C6 (`WHY2025 badge <../../doc/apps/why2025.md>`__).
- ``CONFIG_ESDR_C6_UPDATE_AT_BOOT=n`` leaves a C6 with an image of its own alone.
- Width sorting is off by default: at the desk it found few wide windows and cost the C6 5 to
  12 % of its CPU (M).

Build and flash
***************

Sysbuild with MCUboot, in the flash layout of `micropython <../micropython/README.rst>`__ on the
P4: the two apps update each other over DFU and keep its FAT volume.

.. code-block:: console

   west build --sysbuild -b why2025_badge/esp32p4/hpcore esp-sdr-zephyr/apps/pcap
   west dfu -d build --serial <badge serial>

- From MicroPython or this app, ``west dfu`` downloads into the secondary slot and confirms the
  new image through the shell (`Build and flash <../../doc/apps/build-and-flash.md>`__, "DFU updates").
- The PIE kernels of the filterbank need Espressif's assembler (``riscv32-esp-elf-as``, in the dev
  shell of ``default.nix``).

Usage
*****

Modes
=====

A capture runs one mode, alternates between two, or follows 802.15.4:

.. list-table::
   :header-rows: 1

   * - Mode
     - Constant
     - Host tool
     - Shell
   * - Survey (default)
     - ``PCAP_MODE_SURVEY``
     - default
     - ``pcap start survey``
   * - Channel
     - ``PCAP_MODE_CHANNEL``
     - ``--mode channel``
     - ``pcap start channel``
   * - Alternating
     - ``struct pcap_mode_cfg``
     -
     - ``pcap start alt``
   * - Following 802.15.4
     - ``PCAP_MODE_F_FOLLOW``
     - ``--mode follow``
     - ``pcap start follow``

Survey
------

- The C6's gapless 80 MS/s receive, burst-gated to the 10 us windows that stand out, goes through the
  P4's fixed-point polyphase filterbank (``include/esp_sdr/esdr_pfbq.h``, PIE SIMD) at M = 40.
- That makes 2 MHz channels at 4 MS/s, the widest of the decoded protocols, with a burst detector
  per channel.
- The survey finds and describes bursts across the band, and decodes the short packets that
  survive whole. How much of a burst the C6 keeps whole is in
  `Gapless receive <../../doc/samples/rings.md>`__.

At 40 MS/s (``--survey-rate 40``, ``pcap rate 40``, ``PCAP_MODE_F_HALF``):

.. list-table::
   :header-rows: 1

   * -
     - 80 MS/s
     - 40 MS/s
   * - Span
     - +-40 MHz around the center
     - +-20 MHz
   * - Channels
     - 40 (M = 40)
     - 20 of the same width (M = 20), the edge bin at +-20 MHz left out; not with 16 channels
   * - Bursts kept
     - what the C6 can copy per unit
     - some three times longer
   * - Bluetooth LE at the desk
     - none decoded
     - some 10 packets a second
   * - Beyond the span
     -
     - folds in: a few dB down near 20 MHz out, 15 to 25 dB down from 25 MHz on

Channel
-------

- The C6's paced receive streams one channel gapless at 2 MS/s (``ESDR_MODE_RX``, 8-bit items,
  the LO on the channel, the DC taken out on the C6).
- A burst detector runs over that stream.
- It gets complete Bluetooth LE 1M packets of an advertising channel (2402, 2426 or 2480 MHz).
- Or 802.15.4 frames of a channel 2405 + 5 (n - 11) MHz, read at 4 MS/s through an interpolator.

Alternating
-----------

The capture alternates between the survey and the channel mode with dwell times
(``struct pcap_mode_cfg``); a switch costs some 15 ms of the C6, not measured.

Following 802.15.4
------------------

#. The survey runs until it finds the start of an 802.15.4 frame.
#. Then the channel mode runs on that channel while its frames keep coming: until it has been
   quiet for ``--channel-ms`` (at most 4 times that).
#. Then at least ``--survey-ms`` of the survey again; a channel other than the last one goes
   first.

This gets whole frames of the networks in range without knowing their channels. The sighting
rule is in `Burst gating and detection <../../doc/modem/burst-gating.md>`__, the rest and the measurements in
`pcap internals <../../doc/apps/pcap-internals.md>`__.

Host tools
==========

- `Wireshark <../../doc/apps/pcap/wireshark.md>`__: install the extcap and the dissector, capture.
- `Every channel of a wideband stream <../../doc/apps/pcap/wideband.md>`__: the same records from a
  20 MS/s stream, on the host.

Shell
=====

On the CDC-ACM port, for the bench without the host tool:

.. code-block:: console

   pcap start [survey|channel|alt|follow [survey_ms channel_ms]]
   pcap stop
   pcap freq <MHz>          the survey's centre
   pcap chfreq <MHz>        the channel mode's frequency
   pcap gain <index|auto>
   pcap chan <16|32|40|64|80> [open dB]
   pcap ratio <ratio>       the C6's gapless threshold floor
   pcap wide <0|1>          the C6's width sorting (80 MS/s only)
   pcap rate <80|40>        the survey's rate
   pcap dec <hex>           decoders: ble 1, wpan 2, generic 4, wideband 8, bad CRC 10,
                            ble data 20, comments 40
   pcap stats

Logs go to the console UART (the CH340).

Output format
*************

Sections and interfaces
=======================

One pcapng section per capture (``src/output.c``, ``src/pcapng.c``) holds an SHB and three IDBs in
the order of ``PCAP_IF_*``. ``if_tsresol`` is 9.

.. list-table::
   :header-rows: 1

   * - IDB
     - Link type
     - In the link type's header
   * - 0
     - ``LINKTYPE_BLUETOOTH_LE_LL_WITH_PHDR`` (256)
     - RF channel, access address and its bit errors, CRC flags (checked and valid), PHY (LE 1M
       or 2M)
   * - 1
     - ``LINKTYPE_IEEE802_15_4_TAP`` (283)
     - channel, frequency, LQI, FCS type; the FCS for Wireshark to check
   * - 2
     - ``LINKTYPE_USER0`` (147)
     - the burst record (`Burst records`_)

- An EPB per packet, and an ISB per interface every second (received and dropped).
- A host that comes during a capture gets the section's header first.

Metadata comments
=================

- What does not fit the link type's header goes into a pcapng comment (``frame.comment``,
  ``src/records.c``): frequency, channel, rate, PHY, carrier offset, power and noise floor in
  dBFS, SNR, gain, duration.
- Power is dBFS, not dBm: the radio is not calibrated, so the dBm fields stay unset.

Burst records
=============

- A record is ``struct pcap_burst_hdr`` of ``src/pcap_proto.h``.
- It holds frequency, carrier offset, occupied bandwidth, duration, modulation, symbol rate,
  deviation, power, floor and peak, and the bits sliced at the estimated rate, all best effort.
- The modulation is one of CW, OOK, 2FSK, 4FSK, MSK, BPSK, QPSK and wideband; the classification
  is in `Burst gating and detection <../../doc/modem/burst-gating.md>`__.
- Wireshark shows it through the dissector (`Capturing <../../doc/apps/pcap/wireshark.md>`__).
- Signals wider than several channels (Wi-Fi) come as a record each, without bits.
- The analysis runs in the time the decoders leave.
- A burst filling its channel comes as wideband unanalyzed.
- A burst the analysis has no time for comes with the detector's metadata only (flag
  ``Not analysed``).

Transfers and timestamps
========================

- 4 KiB transfer buffers in internal RAM go out when full or after 50 ms, each ending the host's
  read (a zero-length packet after a whole number of packets).
- A block that does not fit is dropped and counted, never waited for.
- Timestamps are nanoseconds on the stream's axis: the C6's 80 or 40 MS/s clock, or the channel's
  sample index.
- They are anchored to the host's time (``PCAP_REQ_SET_TIME``) at a run's first block.
- So the badge's own clock times the packets: a few milliseconds off the host's, consistent
  within the run.

Results
*******

The runs are on the badge, on the bench, in an office; the log (with the date) is in
`pcap internals <../../doc/apps/pcap-internals.md#measurements-on-the-badge>`__.

- Channel mode on advertising channel 37, 15 s: 2346 Bluetooth LE packets, every CRC good, and
  0 of 4568 bursts lost (M).
- Survey, 15 s: some 10 000 to 20 000 bursts turned into records, most of them wideband, at 83 to
  91 cycles a pair in the filterbank (M).
- 40 MS/s survey on both cores, 30 s: 16 and 0 of some 40 000 bursts lost, 325 to 353 Bluetooth LE
  packets decoded (M).
- 40 MS/s survey on one core, 30 s: a fifth of the bursts lost, 295 to 314 Bluetooth LE packets
  (M).

The comparisons and the later runs are in `pcap internals <../../doc/apps/pcap-internals.md>`__.

Limitations
***********

- The 40 MS/s survey on one core loses a fifth of the bursts (see Results).
- Width sorting is off by default, because it costs the C6 CPU (see The radio).

See also
********

- `pcap internals <../../doc/apps/pcap-internals.md>`__: the P4 pipeline, the follow mode, USB and
  the badge measurements.
- `Burst gating and detection <../../doc/modem/burst-gating.md>`__: detectors, classification and decoders.
- `Gapless receive <../../doc/samples/rings.md>`__: the C6's gapless 80 MS/s receive.
- `osmosdr serial <../osmosdr/doc/serial.rst>`__, `osmosdr on the ESP32-S31 <../osmosdr/doc/s31.rst>`__,
  `micropython <../micropython/README.rst>`__.

.. nav-start

Previous: `ubertooth internals: first measurements and other bugs <../../doc/apps/ubertooth-internals-results.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `pcap reference <../../doc/apps/pcap/index.md>`__

.. nav-end
