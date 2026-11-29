.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_osmosdr:

#######
osmosdr
#######

.. nav-start

Previous: `stream <../stream/README.rst>`__ · Up: `Applications <../../doc/apps/index.md>`__ · Next: `osmosdr_serial <../osmosdr_serial/README.rst>`__

.. nav-end

A USB SDR after HackRF's model, for osmosdr and GNU Radio hosts, on the XIAO ESP32S3.

Overview
********

Vendor control requests set the radio, bulk endpoints carry the samples, one direction at a
time. The protocol is in ``src/esdr_proto.h``, shared with the host tool ``tools/esdr_usb.c``;
`osmosdr_serial <../osmosdr_serial/README.rst>`__, `osmosdr_hs <../osmosdr_hs/README.rst>`__
and `osmosdr_bridge <../osmosdr_bridge/README.rst>`__ speak it too.

Receive
=======

- Gapless I/Q at 500, 250, 125, 62.5, 31.25 or 15.625 kS/s.
- 4, 8 or 16 bit items; 500 kS/s as 4 or 8-bit items only (USB full speed carries some
  1.16 MB/s).
- The ring owns CPU 1 with that CPU's interrupts masked; USB, Wi-Fi and the shell run on CPU 0.
- `Gapless receive <../../doc/samples/rings.md>`__ describes the ring and its decimating filter.

Offset tuning
=============

On by default (``SET_OPTIONS`` bit 0). The centre is exact to the Hz, after the crystal
correction. `Tuning <../../doc/radio/tuning.md>`__ explains where the LO sits and how the ring
removes the offset.

Transmit
========

The host's samples go to the DAC stream. USB flow control paces the host about 50 ms ahead of
the air. `Transmit <../../doc/samples/transmit.md>`__ describes the DAC stream.

Hardware
********

.. list-table::
   :header-rows: 1

   * - Board target
     - Chip
     - Console
     - USB functions
   * - ``xiao_esp32s3/esp32s3/procpu``
     - ESP32-S3
     - CDC-ACM shell
     - the SDR's vendor interface, the console, DFU (MCUboot)

Building and flashing
*********************

.. code-block:: console

   west build --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/osmosdr
   west flash

- The app uses the same USB IDs as the other apps (2fe3:0005); hosts find it by its vendor
  interface and the ``GET_INFO`` magic. `Applications <../../doc/apps/index.md>`__ has the
  host's udev rules.
- The three ring banks leave little internal RAM: sample blocks, filter buffers, the DAC
  stream's buffers and the thread stacks live in ``ESP_SDR_HIGH_RAM``
  (`Code placement <../../doc/dev/code-placement.md>`__, `Chip notes <../../doc/dev/chips.md>`__).
- The first flash goes over USB-Serial-JTAG. Later updates: ``west dfu -s <usb serial>`` (see
  `Applications <../../doc/apps/index.md>`__).

Usage
*****

Host tool
=========

.. code-block:: console

   cc -O2 -Iesp-sdr-zephyr/include -Iesp-sdr-zephyr/apps/osmosdr/src \
      esp-sdr-zephyr/apps/osmosdr/tools/esdr_usb.c \
      -lusb-1.0 -lm -o esdr_usb
   ./esdr_usb -s <serial> info
   ./esdr_usb -s <serial> test-in        # USB throughput in; test-out for out
   ./esdr_usb -s <serial> rx -f 2450e6 -r 250e3 -g 32 -b 16 -t 10 -o rx.cs16
   ./esdr_usb -s <serial> tx -f 2450e6 -r 250e3 -G 4 -T 50e3 -a 0.3 -t 10
   ./esdr_usb -s <serial> trig -f 2440e6 -g 30 -R 8 -t 10 -o snaps.cs8   # a radio with
                                       # ESDR_MODE_TRIGGER: 80 MS/s around each burst

SoapySDR, GNU Radio, gqrx
=========================

``soapy/`` holds a SoapySDR module (``driver=esdr``) over the same protocol:

- receive and transmit, half duplex: activating one direction stops the other;
- CS8, CS16 and CF32;
- gains ``RF`` (receive index) and ``TX`` (power step);
- frequency correction in ppm.

gr-osmosdr reaches it through its ``soapy`` backend, which is how GNU Radio and gqrx use it.

.. code-block:: console

   cmake -S esp-sdr-zephyr/apps/osmosdr/soapy -B build-soapy && cmake --build build-soapy
   export SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy
   SoapySDRUtil --find="driver=esdr"
   gqrx        # device string: soapy=0,driver=esdr  (add ,serial=<serial> for one board)

``port=/dev/...`` in the device string selects the serial link instead, for the ESP32-C6's
`osmosdr_serial <../osmosdr_serial/README.rst>`__ app.

In GNU Radio: ``osmosdr.source(args="numchan=1 soapy=0,driver=esdr")`` and
``osmosdr.sink(...)`` with the same string, at one of the receive rates (500 kS/s down to
15.625 kS/s; other requests get the nearest one, which ``getSampleRate()`` reports). Changing a
setting while streaming restarts the device's stream: expect a few ms of zeros.

The ESP32-S31 over Ethernet: ``vrt=<address>``
----------------------------------------------

``vrt=<address>[:port]`` selects a third link: the ESP32-S31's VITA 49.2 stream over UDP, CS8 native. Three images
answer on the board's port 4992 (one subscriber each), and the module tells them apart when the device opens:

.. list-table::
    :header-rows: 1

    * - Image
      - Device
      - How it is told
    * - the receive-only image (older firmware)
      - 1 RX channel, 0 TX
      - answers the state query, not a TXGO
    * - the transmit-only image (older firmware, below)
      - 0 RX channels, 1 TX
      - answers a TXGO (and a TXPG), not the state query
    * - `vrt_49_2 <../vrt_49_2/README.rst>`__ (the half duplex image, below)
      - 1 RX channel and 1 TX channel, ``getFullDuplex()`` false
      - answers both

The rest of this section is the receive side, the same for the receive-only image and ``vrt_49_2``:

.. code-block:: console

   SoapySDRUtil --probe="driver=esdr,vrt=192.0.2.10"
   gqrx        # device string: soapy=0,driver=esdr,vrt=fe80::1234%eth0

Address forms: ``192.0.2.10``, ``host.name``, ``192.0.2.10:4992``, a link-local IPv6
address with its interface ``fe80::1234%enp3s0`` (a bare IPv6 address has no port; with one,
``[fe80::1234%enp3s0]:4992``). ``vrt_port=<port>`` is the same as the port in the address; the
default is 4992. The board is named, not found: ``--find`` only echoes the arguments, nothing
is sent until the device opens. Opening asks the board for its state (a VITA command packet with
no settings: it does not subscribe). Each address of the name is tried in turn, IPv6 (link-local, then
the others) before IPv4, with 1.5 s for each to answer; if none does, opening fails with an error
saying how many were tried.

How it works (``VrtLink`` in ``SoapyEsdr.cpp``, the packet words in ``vrt_wire.h``):

- One UDP socket, ``connect()``ed to the board and used both ways. The board answers from its
  port 4992, so no inbound firewall rule is needed. Addresses are tried IPv6 first (link-local,
  other IPv6), then IPv4. Subscription as the board's README: ``VRTS`` is answered ``VRTC`` + cookie,
  ``VRTS`` + cookie subscribes (``VRTK``) and is renewed every 250 ms (the board drops a host after 5 s without a renewal and, flooded, loses most of what it receives; it takes 60 datagrams a second from the subscriber; a fresh ``VRTC`` means a
  stale cookie or a reboot: the new one is used, the settings are sent again), ``VRTX`` + cookie
  when the stream stops. ``VRTB`` (another host has the stream) is an error at activation saying
  so; ``vrt_takeover=1`` in the device string sends ``VRTT`` + cookie at activation to take it
  over (never on a renewal: a host that was taken over is not taken back, no ping-pong). Settings
  are sent only once subscribed and repeated until acknowledged. The query at open needs no subscription. The receive buffer is the largest the system grants
  without root (``net.core.rmem_max``; the log line at open says what it got: at 20 MS/s and up,
  ``sysctl -w net.core.rmem_max=134217728`` as root is worth it), ``SO_RXQ_OVFL`` counts datagrams
  the kernel dropped.
- Frequency, gain and sample rate are the command packets of ``vrt_49_2/tools/vrt_udp.c`` (stream
  ID ``0x5d5d0001``, frequency in Hz, gain stage 1 as the PHY's gain index or ``-1`` for
  automatic, sample rate), sent as execute and query state: the board applies them, answers with
  the execution acknowledge (a refusal names the fields, the log says which and what was sent),
  then with the query-state acknowledge, which carries its **settings epoch**: an 8 bit counter
  (state and event indicators, user bits 7..0) that goes up by one at every accepted change that
  restarts the ring and stays where it is for a command that changes nothing. Every run's context
  carries it. Samples count only while the last context has the epoch of the last acknowledged
  command (equal, nothing else: no frequency tolerance, no waiting time), so a retune of 1 Hz is
  told from the old run exactly, a lost command or acknowledge is sent again until it is
  acknowledged, and a reboot (epoch 0 again, the subscription renewed with a fresh cookie, or the
  link back after 5 s) makes the module send its settings again. A command is not a subscription.
  While streaming one worker thread sends the changes: the latest want wins, at most 20 commands a
  second (a drag does not queue), unless the want is exactly what the board last took (no command,
  no restart, no blackout: gqrx repeats values often). A call of the application waits at most 0.5 s
  for the board's answer; a refusal returns an error and the want is back at what the board
  has (also one that arrives later: ``getFrequency()``, ``getSampleRate()`` and ``getGain()`` read
  the link's want); while the link is gone or the stream taken by another host the call only keeps
  the setting, and it goes out when the link is back. A set made during the activation is not lost.
  The board restarts its ring for a change (a gap of tens of ms: zero filled; the samples of a refused
  change are not lost).
- **The board cannot be asked for its ranges**, so the module uses the app's fixed values:
  2200 to 2900 MHz, gain index 0 to 71 (a table index, not dB) and automatic, rates 80, 40, 20, 16, 10,
  8, 5, 4, 3.2, 2.5, 2, 1.6, 1.25, 1, 0.8 and 0.64 MS/s (the nearest is taken, as on USB). At 80 MS/s the
  board's 4+4 bit mode sends one byte a sample, I in the high nibble, which the module unpacks to the same
  CS8 as the other rates (the payload format of the context says which; the nibbles are four of the receiver's ten
  bits, so a CS8 sample is a multiple of 16 and its low bits are zero). The trailer's over-range indicator is never
  set at 80 MS/s (a value beyond the 4 bit window wraps to a small one of the other sign instead of saturating, and
  the board cannot see it): the module does not use that indicator at any rate, and a host that does must not read
  its absence as headroom there. Whether the board has that mode is asked
  at open, before the subscription and without changing anything: a dry run (the action mode that applies nothing)
  with a validation acknowledge, the rate 80e6 and the 4 bit payload format. A board with the mode answers with no
  errors; one without it names the rate or the format as out of range, and the firmware before the probe does not
  answer a host that is not the subscriber (the open waits for it 250 ms, or twice the round trip of the state query
  before it on a slow link, at most 500 ms; the probe goes again halfway, in case a datagram was lost). 80 MS/s is
  among the rates (``listSampleRates()``, ``getSampleRateRange()`` and the rounding) only if the answer was clean, so
  on any other board the nearest rate of 60 MS/s is 40 MS/s and ``getSampleRate()`` never says 80 MS/s. A board that
  answers the probe and then refuses the rate (the refusal as out of range) is learned at the activation or while
  streaming: the module warns, drops 80 MS/s and runs 40 MS/s (a rate the application set meanwhile wins), and offers
  it again when it meets the board after a reboot or a link outage, back at what the probe said. A run that does
  not start (the board's ring gives up after refused starts, and says so in a context of that run with the Valid Data
  indicator of its state and event word enabled and clear, once a second, and sends no data) is a failure of the
  epoch the module set: at 80 MS/s it is taken like the refusal (80 MS/s dropped, 40 MS/s sent, one warning); at any
  other rate the activation fails, or ``readStream()`` returns ``SOAPY_SDR_STREAM_ERROR`` while streaming, with the
  cause in the log, until other settings are set (a failed context of another epoch is ignored). No
  transmit, no bandwidth, no frequency correction, no temperature or calibration sensors. The current
  frequency (to a whole kHz), gain and rate are read from the board at open.
- One receive thread (``recvmmsg``, 64 datagrams a call) parses each data packet (stream ID,
  trailer, time) and repacks the int8 I,Q pairs as the receive blocks the other links deliver, so
  the code after the link is shared and CS8, CS16 and CF32 work as there. The block index is the
  sample index from the packet time (seconds and picoseconds against the rate): a lost packet is a
  jump in it, which the module fills with zeros up to 1 M samples (the time axis stays continuous,
  as on USB) and reports as ``SOAPY_SDR_END_BURST`` beyond. The packet count (modulo 16) is a check
  for losses the time does not show; a packet behind the time (reordered, up to 100 ms) is dropped.
  A restart on the board (time going back, a rate change in a context packet) is reported as a
  loss too. Context packets keep the rate (and the centre frequency, sensor ``vrt_rf_hz``).
- Nothing (no data or context packet) for 5 s means the link is gone: a warning in the log, ``readStream()`` keeps returning
  ``SOAPY_SDR_TIMEOUT``, the renewals go on and when the board answers again the settings are sent
  again (it may have rebooted and started with its defaults).
- Counters (sensors ``vrt_packets``, ``vrt_lost_packets``, ``vrt_lost_samples``,
  ``vrt_board_dropped_samples`` (the trailer's sample loss), ``vrt_kernel_drops``,
  ``vrt_late_packets``, ``vrt_restarts``, ``vrt_bad_packets``, ``vrt_link_up``) and a line in the log when the stream stops.

Not done: stream timestamps (``readStream()`` returns no time; the VRT time is used for the index
only), the 4-bit wire format. Transmit to the ESP32-S31 is the next section.

Transmit over Ethernet: a transmit-only board
---------------------------------------------

The same ``vrt=<address>`` reaches the S31's DAC stream (``doc/dev/txs.md``, "Network protocol") of a transmit-only
image (older firmware: ``vrt_49_2`` is the image that transmits now, below), which only transmits: its UDP port 4992 answers the cookie
handshake (``VRTS``/``VRTC``) but no VITA command, so opening it logs "transmit image" after 1.5 to 2.0 s
(three unanswered state queries, then a TXGO sent before subscribing, which any transmit image answers with a TXAK
"not the subscriber", or a TXPG after the cookie handshake, answered with a TXPO) and the device has **1 TX channel and 0 RX channels**
(a receive-only board has 1 RX and 0 TX; opening that one takes about 0.4 s longer than before, for the TXGOs nobody answers). The TX stream is driven by the core of the command line sender
``vrt_tx`` (``vrt_49_2/tools/tx_core.h``, the same code): credit limited bursts paced by the board's own
status records, a sender thread fed from a ring.

.. code-block:: console

   SoapySDRUtil --probe="driver=esdr,vrt=fe80::1234%eth0"

.. code-block:: text

   ----------------------------------------------------
   -- Device identification
   ----------------------------------------------------
     driver=esdr
     hardware=ESP-SDR transmit-only (DAC stream over UDP)
     serial=vrt:127.0.0.1:24777

   ----------------------------------------------------
   -- Peripheral summary
   ----------------------------------------------------
     Channels: 0 Rx, 1 Tx
     Timestamps: NO
     Sensors: vrt_tx_packets, vrt_tx_underruns, vrt_tx_lost_words, vrt_tx_late_words, vrt_tx_resyncs, vrt_tx_clipped
        * vrt_tx_packets (VRT link: tx_packets): 0
        * vrt_tx_underruns (VRT link: tx_underruns): 0
        * vrt_tx_lost_words (VRT link: tx_lost_words): 0
        * vrt_tx_late_words (VRT link: tx_late_words): 0
        * vrt_tx_resyncs (VRT link: tx_resyncs): 0
        * vrt_tx_clipped (VRT link: tx_clipped): 0

   ----------------------------------------------------
   -- TX Channel 0
   ----------------------------------------------------
     Full-duplex: NO
     Supports AGC: NO
     Stream formats: CS8, CS16, CF32
     Native format: CS8 [full-scale=127]
     Full gain range: [0, 0, 1] dB
       TX gain range: [0, 0, 1] dB
     Full freq range: [2400, 2483.5] MHz
     Sample rates: 20, 40 MSps

(The probe above is from a run against ``tx_fake`` on the loopback, ``driver=esdr,vrt=127.0.0.1,vrt_port=...,vrt_dport=...``,
with SoapySDR from nixpkgs; the exact text depends on the SoapySDR version. The TX frequency range is where the board allows RF:
the carrier itself is set on the board.)

Device arguments (all optional, in the device string after ``vrt=``):

.. list-table::
    :header-rows: 1

    * - Argument
      - Default
      - Meaning
    * - ``vrt_dport``
      - 4994
      - the board's data port (``vrt_port`` is the control port, 4992)
    * - ``tx_rf``
      - 0
      - 1 asks for RF (TXGO flag): the board must be armed (below). Off by default so that test runs never
        transmit: the DAC runs and the chain stays off
    * - ``tx_arm_wait``
      - 60
      - seconds to wait for ``tx arm`` on the board when RF is refused with code 5
    * - ``tx_max_amp``
      - 4
      - the largest ``|I|`` or ``|Q|`` in ``iq8`` counts (1 count = 4 DAC counts of +-511; ``vrt_tx --max-amp``).
        The board does not clip, so the driver saturates every sample to this and counts the clipped ones
        (sensor ``vrt_tx_clipped``, one warning in the log per stream)
    * - ``tx_allow_amp``
      - 0
      - 1: no limit but the full scale (127, or 511 DAC counts with ``tx_fmt=w32``)
    * - ``tx_fmt``
      - ``iq8``
      - the wire format: ``iq8`` (8+8 bit, 702 samples a packet) or ``w32`` (ready 10+10 bit DAC words,
        351 a packet; at 20 MS/s only, see ``tx_max_mbps``)
    * - ``tx_max_mbps``
      - 900
      - cap of the wire rate (the sender paces its bursts to it); a stream that does not fit is refused at
        activation (``w32`` at 40 MS/s is 1.3 Gb/s; ``iq8`` at 40 MS/s 660 Mb/s). A loopback has no wire:
        raise it there
    * - ``tx_ring_ms``
      - 50
      - the ring between ``writeStream()`` and the sender thread, in milliseconds of samples: this is
        the jitter of the application the stream absorbs, and the latency it adds
    * - ``tx_rt``
      - 0
      - 1: the sender thread asks for SCHED_FIFO 20 (as ``vrt_tx --rt``; needs the privilege, else it logs and goes on)
    * - ``tx_spin_us``
      - 30
      - the sender's last microseconds before each wake time are spun, not slept

Formats: **CS8** is native (iq8 as is, full scale 127). **CS16** is shifted right by 8 to iq8 (32767 is 127), or
by 6 to a 10 bit DAC word with ``tx_fmt=w32``. **CF32** is scaled by 127 (by 511 with ``w32``) and saturated;
1.0 is full scale. With the default ``tx_max_amp=4`` full scale is *clipped* to 4 counts: a CF32 or CS16
flowgraph should scale its output to about 4/127 (0.03) or set ``tx_max_amp``/``tx_allow_amp`` knowingly.
Only 20 and 40 MS/s exist (``setSampleRate`` takes the nearest; ``getSampleRateRange`` lists both).

**20 MS/s is clean, 40 MS/s underruns now and then on a normal desktop host.** Measured against the real board
(a transmit-only image on the S31 CoreBoard, 2026-11-29, RF off, the PC on a USB Ethernet adapter, ping RTT about 0.3 ms):
at 20 MS/s ``vrt_tx`` (30 s) and this module (CS8, 20 s) had no underruns, lost or late words. At 40 MS/s
``vrt_tx`` (30 s) had 30 underruns, 7 resyncs and 249,683 late words; this module (20 s) had UNDERFLOW 5, 2 resyncs and 39,474 late
words with CS8, and 9 underruns, 3 resyncs and 41,563 late words with CF32 (no lost words in any of them). The board's credit
carries 0.33 ms of delay at 40 MS/s (a window is 0.82 ms), and a desktop's scheduler uses that up now and then: the module's sender
is no worse than ``vrt_tx`` here. What may help, in this order (none of it measured on the board yet): ``tx_rt=1`` (SCHED_FIFO 20 for
the sender, as ``vrt_tx --rt``; it needs the privilege, e.g. ``ulimit -r`` or CAP_SYS_NICE), a wired NIC instead of a USB adapter, the
CPU governor on ``performance``, a quiet host. A larger ``tx_spin_us`` did not help in the loopback tests. The
UNDERFLOW and TIME_ERROR events and the ``vrt_tx_*`` sensors say what happened; the board plays zeros for what it did not get, so an
occasional underrun at 40 MS/s is a click or a gap in the signal, not a stop.

**Arming flow** (RF off first, with no antenna or a dummy load):

1. On the board's UART: ``tx init <MHz>`` (the carrier; default 2437). The module cannot retune over the
   network yet: ``setFrequency(TX)`` only stores the value and logs once that it must match the board.
2. Without ``tx_rf=1`` nothing is radiated: the DAC plays and the chain stays off.
3. With ``tx_rf=1`` the module sends TXGO with the RF flag. The board refuses it (code 5) until
   ``tx arm <minutes>`` is typed on its UART *after* the host has subscribed: the module keeps its
   subscription, logs once ``waiting for `tx arm <minutes>` on the board's UART (subscriber <address>)``,
   asks again every second for ``tx_arm_wait`` seconds, and fails the activation if it was not armed.
   The arming belongs to the subscriber shown there (a new subscriber, a takeover, VRTX or 5 s of silence
   disarms; so does ``END_BURST``: the next burst needs ``tx arm`` again).
4. ``setGain(TX)`` does nothing (logged once): the amplitude is the sample scale.

Other activation errors are explicit: busy (another host, or a run that ended and was not reset),
code 6 (not the subscriber), a board that answers the subscription but not TXGO ("does not run
the transmit side": a receive-only board does not know TXGO), no answer at all. The board has no receive
path in this image: ``activateStream`` of RX on the transmit image, or of one direction while the other is
active on one link, is refused with that reason.

Streaming behaviour: ``writeStream()`` blocks up to the timeout while the ring is full (the sender is paced to
the board's play position, so a producer is slowed to the sample rate) and returns ``SOAPY_SDR_TIMEOUT`` when
nothing fit. The sender starts when the ring holds a quarter of itself (or after 60 ms). If the application
falls behind and the board has less than half a window (16384 samples) of data ahead, the sender plays zeros
and the application gets ``SOAPY_SDR_UNDERFLOW`` from ``readStreamStatus()``; the board's own underruns
count as UNDERFLOW too, late, lost words and resyncs as ``SOAPY_SDR_TIME_ERROR``. ``SOAPY_SDR_END_BURST``
in ``writeStream()`` drains the ring, sends TXEN and ends the session; ``readStreamStatus()`` returns 0 with
``SOAPY_SDR_END_BURST`` when the board says it has ended, once for each burst (the events are kept until read, also when the
next burst has started). ``deactivateStream`` drains the ring the same way and waits up to ``tx_ring_ms`` + 6 s, plus
``tx_arm_wait`` with RF, also for a burst still waiting for its session, and logs what it could not play; called from another
thread while ``activateStream`` still waits for the run (or for ``tx arm``) it ends that wait at once. The next ``writeStream()``
after an ``END_BURST`` waits for the old session to end and starts a new one (a new handshake, a second or so). Timestamps
(``SOAPY_SDR_HAS_TIME``) are ignored: the samples are played in the order written, as soon as the board has them. A run lasts at
most 3600 s (the board's limit); then ``writeStream()`` fails.

GNU Radio (osmosdr or soapy sink, same device string; ``sample_rate`` 20e6 or 40e6, a sink amplitude of 0.03 in
CF32 for 4 counts; the module's log says what it did):

.. code-block:: python

   from gnuradio import gr, analog, blocks, osmosdr
   tb = gr.top_block()
   src = analog.sig_source_c(20e6, analog.GR_COS_WAVE, 1e6, 0.03)
   snk = osmosdr.sink(args="numchan=1 soapy=0,driver=esdr,vrt=fe80::1234%eth0")
   snk.set_sample_rate(20e6)
   snk.set_center_freq(2437e6)   # only noted: set the carrier with `tx init 2437` on the board
   tb.connect(src, snk)
   tb.run()

With gr-soapy the sink block takes ``driver=esdr,vrt=...`` as its device argument and the same rate; the
stream format is CF32 (or CS8 for iq8 sources). Test without RF first: leave ``tx_rf`` off and read ``tx net`` on
the board (``apps/vrt_49_2/doc/transmit.rst``).

Tests (no board): ``tests/loopback_test.sh`` runs ``tests/soapy_tx.c`` against ``vrt_49_2/tools/tx_fake``
on the loopback when given the two binaries; see the header of that script.

Half duplex over Ethernet: the ``vrt_49_2`` board
-------------------------------------------------

`vrt_49_2 <../vrt_49_2/README.rst>`__ is one S31 image that receives (as the receive-only image did) and transmits (as
the transmit-only one did), **one at a time**, on one port with one subscriber: ``SoapySDRUtil --probe`` shows ``Channels: 1 Rx, 1 Tx``,
hardware ``ESP-SDR vrt_49_2 (half duplex VITA 49.2 over UDP)``. Opening it takes the state query (it answers it in every mode, from any
host, two a second from a source) and a TXGO before subscribing, with the rate 0 (answered "not the subscriber", code 6: a stranger is
told that before anything else is looked at, so it starts nothing, and even the subscriber's would be refused): both answered means
this image, also when another application has the board. A TXGO answered but the query not is asked again (up to 3 times, 0.1 s
apart) before the module decides it is the transmit-only image: silence proves nothing, a lost or rate limited answer is silent too. The receive stream is what the sections above describe, the transmit stream is
the one of the transmit-only section above (the same arguments, formats and arming), and the two share the board in this way:

- **One application, one device (a GNU Radio flowgraph with a source and a sink): the transmit stream pauses the receive
  stream, and it resumes by itself.** Activating TX while RX is active makes the board stop receiving (it does that on the TXGO);
  the RX stream stays activated, ``readStream()`` returns ``SOAPY_SDR_TIMEOUT`` while the run goes on (no error: the
  flowgraph keeps running), and the log says so once. When the transmit stream is deactivated the board is heard receiving
  again and the module resumes: the first samples after the pause come with ``SOAPY_SDR_END_BURST`` (the discontinuity: the board's
  receive mode began again, the sample axis continues from where it was, there are no time stamps to jump). The module
  keeps the subscription during the run (no VRTX at the end of a transmit session while the receive stream is active) and its
  renewals go on, so the board goes back to receiving by itself, within a few hundred ms of the end of the run on the board.
  A setting made on the receive side meanwhile (``setFrequency()``, ``setSampleRate()``, ``setGain()``) is only kept: the board does
  not take settings in a run, and the module sends it when the receive mode is back (the board's ring restarts for it: a gap of
  tens of ms, zero filled as always). A setting still differing from what the board last confirmed is held back until it does confirm it, so no
  sample of the old frequency or rate is delivered after ``setFrequency()`` or ``setSampleRate()`` returned. No 5 s "link lost" is reported
  for the silence of a run that is live (not after a failed run, not in the pause between bursts: there the board is receiving, and silence
  is silence); a transmit stream that fails (the board rebooted) is a lost link for the receive stream, too (``vrt_link_up`` goes down).
- **Both activated at once** (GNU Radio starts a source and a sink in their own threads, on the one cached device): the decision is
  made under one lock, in either order, any number of times; both succeed, none of them kills the other's run (``tests/soapy_hdx -X``).
  Whichever is second waits for the other's start to finish (the transmit stream's activation takes about half a second anyway: the board's
  switch of the mode).
- **The other order**: activating RX while TX is active succeeds and the stream is armed: it delivers nothing until the transmit stream
  is deactivated, then starts as above. If the transmit activation then fails (another application has the board, ``-EBUSY``), the armed
  receive stream cannot start either: its next ``readStream()`` returns ``SOAPY_SDR_STREAM_ERROR`` and the log says why, it does not time out forever.
- Each ``END_BURST`` of the transmit stream ends its run and the board returns to receiving, **while the transmit stream stays activated**:
  the receive stream delivers again in the gap (the first samples with ``SOAPY_SDR_END_BURST``) and is paused again by the next burst
  (a second or so of handshake, as in the transmit-only section above). A flowgraph with a burst sink and a source runs as it would on two
  devices, except that nothing is received during a burst (``tests/soapy_hdx -G``).
- **Letting go.** The subscription is the board's one subscriber: when both streams are gone it is let go of (VRTX), also when the last
  stream to go was the transmit stream whose own VRTX had been held back for the receive stream's sake (the module remembers it is owed),
  so another application subscribes at once and is not told VRTB (``tests/soapy_hdx -O``).
- **Another application (another process, another device instance) never pauses anything.** While one has the board, receiving or
  transmitting, the other's ``activateStream()`` (RX: ``VRTB``; TX: ``VRTB`` or ``TXAK`` code 6) returns ``-EBUSY`` (-16, not a SoapySDR
  code: ``SoapySDR_errToStr()`` says unknown) and the log says "busy: another application has the board"; the first application is not
  disturbed. The board's switch of the mode can be slow (a second or two from the TXGO to its acknowledge): the TXGO is repeated meanwhile, the activation just takes that long. ``vrt_takeover=1`` is the explicit takeover, as for the receive-only image.
- A one core build (``onecore.conf``) or the injector build cannot transmit: the TXGO is answered TXAK code 8 and
  ``activateStream()`` of the TX stream fails with "this image does not transmit".
- ``tx_rf`` and the RF arming are as for the transmit-only image: RF is off unless ``tx_rf=1`` and ``tx arm`` on the board.

The numbers on the board are in "Measured on the board" of ``doc/dev/txs.md``. Tests (no board): ``tests/vrt_sim.c -H`` is a half
duplex fake of this image and ``tests/soapy_hdx.c`` is the one-device test; ``tests/loopback_test.sh`` runs them when given
``soapy_hdx`` as its sixth argument.

gqrx
----

The development shell has gqrx and the module (``SOAPY_SDR_PLUGIN_PATH`` is set), nothing to build::

   nix-shell shell.nix --run gqrx

Elsewhere build the module (above) or ``nix-build -A soapy-esdr``, against the SoapySDR gqrx uses, and
set ``SOAPY_SDR_PLUGIN_PATH`` to its directory.

*File, Configure I/O devices*: device ``Other``, device string
``soapy=0,driver=esdr,vrt=fe80::1234%eth0`` (the board's IPv6 address, link-local with the PC's
interface, or its IPv4 address; ``soapy=0`` is needed), input rate ``20000000`` (any rate above;
gqrx also offers 40000000), decimation ``None`` (or more: the reduction happens in gqrx, after the
whole stream has arrived), bandwidth ``0`` (ignored), LNB LO ``0``. On the main window: the
frequency must lie in 2200 to 2900 MHz; the *RF* gain slider is the PHY's gain index 0 to 71
(*Hardware AGC* is automatic gain, ``-1``). Expect on the wire (IPv4, MTU 1492): 2 bytes a sample
plus 66 bytes of headers per 1440 bytes: 20 MS/s is 40 MB/s of samples, about 28k packets/s and
340 Mb/s; 40 MS/s is 80 MB/s, 55.6k packets/s and 670 Mb/s, which needs a gigabit link, a
large ``rmem_max`` and gqrx cores to spare (gqrx works in complex floats: 40 MS/s is 320 MB/s inside
the process; start at 8 or 10 MS/s and go up while the log shows no ``kernel dropped`` and the
waterfall no zero bursts). The log line when the stream stops (``esdr: vrt: ... lost ...``) says
how many packets and samples went missing.

Stream arguments
================

``getStreamArgsInfo()`` lists the receive stream arguments, which gr-soapy checks:

.. list-table::
   :header-rows: 1

   * - Argument
     - Effect
   * - ``bits=4``
     - 4-bit items on the wire
   * - ``trigger=<ratio>`` (``post=<samples>``)
     - for a radio with the trigger mode, the WHY2025 badge's C6 directly or through its
       bridge: the stream carries 80 MS/s snapshots of 16320 samples around each burst, one
       after another, and the sample rate does not apply

With GNU Radio's ``soapy.source(..., "trigger=4", ...)`` and the Communicator sending bursts, 58
snapshots arrived in 8 s, none lost. `Burst capture <../../doc/samples/bursts.md>`__ explains
the triggered snapshots.

Spectrum viewer
===============

``tools/esdr_scope.py`` is a small standalone GNU Radio + PyQt5 app: one window, a frequency
spectrum above a waterfall, with on-screen frequency, sample rate, gain and ppm correction
controls. It talks to the board through the SoapySDR module above (build that first).

.. code-block:: console

   esp-sdr-zephyr/apps/osmosdr/tools/esdr_scope.sh --serial <serial> \
       --freq 2450e6 --rate 250e3 --gain 32 --corr -7.5

``esdr_scope.sh`` runs the script with GNU Radio's own Python (PyQt5 and ``gnuradio.qtgui``
live there) and the Qt platform plugin path, both found from the ``gnuradio-companion`` wrapper
nixpkgs builds, so it needs no changes to the project's ``shell.nix``.

Protocol
********

Vendor requests
===============

Vendor requests to the device (``bmRequestType`` 0x40 / 0xc0), all values little endian. This
table is the reference for every osmosdr app.

.. list-table::
   :header-rows: 1

   * - Request
     - Value / data
   * - ``GET_INFO`` (0x01, in)
     - ``struct esdr_info``: firmware, tuning range, rates, gain ranges
   * - ``SET_MODE`` (0x02)
     - off 0, receive 1, transmit 2; throughput tests 0x10 (in), 0x11 (out)
   * - ``SET_FREQ`` (0x03)
     - centre in Hz, 8 bytes
   * - ``SET_SAMPLE_RATE`` (0x04)
     - Hz, 4 bytes; the nearest supported rate is taken (on a log scale, of ``GET_RATES``'s
       where there is the list)
   * - ``SET_RX_GAIN`` (0x05)
     - PHY gain index 0 to 82 (not dB), or 0xffff for the hardware AGC
   * - ``SET_TX_GAIN`` (0x06)
     - power step 0 (weakest) to 17
   * - ``SET_BANDWIDTH`` (0x07)
     - analog low-pass in Hz (13 to 69 MHz two-sided), 0 for the PHY's
   * - ``SET_FORMAT`` (0x08)
     - 4, 8 or 16 bits per I and Q item (4: one byte a sample, I in bits 3:0, Q in 7:4,
       signed, receive only; Soapy stream argument ``bits=4``)
   * - ``SET_FREQ_CORR`` (0x09)
     - crystal correction in ppb, 4 bytes signed
   * - ``GET_STATE`` (0x0a, in) / ``GET_STATS`` (0x0b, in)
     - settings as applied (``struct esdr_state``, see `The state's status`_), counters
   * - ``SET_OPTIONS`` (0x0c)
     - bit 0: offset tuning (default on)
   * - ``SET_DIGITAL_GAIN`` (0x0d)
     - dB in steps of 6 up to 42, or 0xffff: 24 dB at 8 bit, 0 at 16
   * - ``GET_TEMP`` (0x18, in)
     - die temperature in 0.1 degC, 2 bytes signed (-ENOTSUP without the sensor)
   * - ``GET_CAL`` (0x19, in)
     - the device's own crystal correction (see `Calibration requests`_)
   * - ``SET_CAL`` (0x1a)
     - a crystal calibration for the device to keep (see `Calibration requests`_)
   * - ``GET_RATES`` (0x1c, in)
     - the receive rates in Hz, 4 bytes each, fastest first, the reply's length giving their
       number; only where ``esdr_info.caps`` has ``ESDR_CAP_RATE_LIST`` (osmosdr_hs). The
       ``rx_rate_max_hz >> k`` of ``GET_INFO`` are among them for hosts that know only those

The state's status
------------------

The state's last field, ``status``, came later: ``ESDR_STATE_MIN_SIZE`` is what every device
sends.

- So far ``apps/osmosdr_serial`` sets it: ``ESDR_STATUS_LO_CHECKED`` where its chip checks the
  PLL's VCO after a tune (not the C5 nor the classic ESP32).
- ``ESDR_STATUS_LO_UNLOCKED`` where the last tune left it outside its window or the radio
  refused the frequency.
- The request that tuned does not fail for it: a tune is applied as asked, after the reply.
- This app and ``apps/osmosdr_hs`` send 0.

Calibration requests
--------------------

``GET_CAL`` reads the device's own crystal correction, ``SET_CAL`` gives it a calibration to
keep. Their payloads (``struct esdr_cal`` and the ``SET_CAL`` kinds by ``wValue``) are in
`Crystal calibration <../../doc/radio/crystal-calibration.md>`__, which also measures the crystal
error.

This app answers ``GET_CAL`` only; the serial transport and the MicroPython radios take both.

Output format
*************

Sample blocks
=============

Receive data comes in 4096-byte blocks on bulk IN: a 16-byte header, then interleaved I/Q. The
header holds:

- the magic ``EBLK``;
- flags;
- the sample count;
- the index of the first sample on the stream's time axis.

A jump in the index is a gap: the host did not read in time, or a retune restarted the ring.
The host fills it with zeros to keep the time axis.

Transmit data is plain interleaved I/Q on bulk OUT.

Changing a setting while streaming restarts the ring (a gap of about 4 ms for a retune) or the
transmit session.

Measurements
************

Two XIAO ESP32S3 boards cabled through a 30 dB attenuator.
`Host transports <../../doc/samples/transports.md>`__ has the vendor bulk capacity of USB full
speed.

.. list-table::
   :header-rows: 1

   * - Test
     - Result
   * - Receive 250 kS/s, 16 bit (1.0 MB/s) and 8 bit, with fine tuning
     - 60 s, 15.0 M samples, no gaps. The filter takes 12.7 to 13.3 of the 15 cycles per input
       pair CPU 1 has at 16 MS/s (``sdr bench`` breaks it down)
   * - Transmit 250 kS/s from the host
     - 66 s, nothing dropped, no underruns
   * - A tone from one board, received on the other
     - lands where expected, after the 7.5 ppm crystal correction between the two boards, to
       within their drift of about 100 Hz. The other board's carrier leak is about 40 dB down,
       the image about 43 dB
   * - Receive to transmit and back on one board
     - no errors
   * - GNU Radio 3.10 through gr-osmosdr's soapy backend
     - 20 s at 250 and 125 kS/s with no gaps (the module logs its counters when a stream
       stops); transmit a ``sig_source`` tone for 7 s, nothing dropped
   * - ``SoapySDRUtil --rate``
     - 0.24 MS/s (start included)

Limitations
***********

- USB full speed caps receive at 500 kS/s, 8-bit items (1.0 MB/s, gapless in 5 s runs) or
  4-bit ones (0.5 MB/s, a tone 1 dB lower over the floor than at 8 bit); 32 times decimation
  leaves the filter 14.4 of its 15 cycles a pair.
- Transmit interpolates linearly: images at multiples of the sample rate are only attenuated by
  the interpolator's sinc squared response.
- Gains are uncalibrated PHY indices; the crystal error (several ppm) needs ``SET_FREQ_CORR``
  (`Crystal calibration <../../doc/radio/crystal-calibration.md>`__ measures it against an LTE
  cell).
- No flash writes while streaming: the ring CPU runs with interrupts masked. DFU stops the
  stream first.

See also
********

- `osmosdr_serial <../osmosdr_serial/README.rst>`__, `osmosdr_hs <../osmosdr_hs/README.rst>`__
  and `osmosdr_bridge <../osmosdr_bridge/README.rst>`__: the same protocol on other chips and
  links.
- `Gapless receive <../../doc/samples/rings.md>`__: the receive ring.
- `Transmit <../../doc/samples/transmit.md>`__: the DAC stream.
- `Host transports <../../doc/samples/transports.md>`__: the vendor bulk link among the others.
- `Applications <../../doc/apps/index.md>`__: USB IDs, udev rules and DFU updates.

.. nav-start

Previous: `stream <../stream/README.rst>`__ · Up: `Applications <../../doc/apps/index.md>`__ · Next: `osmosdr_serial <../osmosdr_serial/README.rst>`__

.. nav-end
