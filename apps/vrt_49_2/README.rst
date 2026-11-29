ESP-SDR half duplex VITA 49.2 over Ethernet
###########################################

The ESP32-S31-Function-CoreBoard-1 as one VITA 49.2 radio on the gigabit Ethernet: gapless I/Q from the diag16 ring to
a host (the receive mode, what ``apps/stream_eth`` does: up to 40 MS/s, ``vrt_udp``, GNU Radio, gqrx) and the DAC
streamed by whole-group ownership flips from the host (the transmit mode, what ``apps/txstream_eth`` does: 20 or 40
MS/s, ``vrt_tx``), one at a time, in one image, on one UDP port (4992) with one subscriber. The two old apps stay
until the host side moves over; this one is built from them (the file map below).

Build (from the workspace root)::

    .claude/coord/wt.sh <stream> 'west build -p -b esp32s31_function_coreboard/esp32s31/hpcore \
        $W/apps/vrt_49_2 -d build-clanker/esp32s31_function_coreboard/<stream>-vrt'

The link runs ``scripts/tcm_groups.py --hdx`` (a post-link target of the app): it fails the build when groups 1
and 2 hold anything but the receive mode's data and the ring, when the library's objects are not where they belong,
or when the guard at the foot of group 3 is not there. Variants (``-DEXTRA_CONF_FILE=...``, ``sample.yaml``):

``onecore.conf``
    One core, receive only. The transmit mode needs two (the flip thread owns CPU 1, the network and the status
    thread CPU 0: ``k_thread_cpu_pin``, ``CONFIG_SMP`` and the CPU mask), and the half duplex layout's DAC banks
    are the only reason for the layout's groups. ``CONFIG_APP_VRT_TX`` depends on ``SMP``, so none of the transmit
    mode is built and a TXGO is answered with the TXAK code 8 (``TXP_UNSUPPORTED``, "this image does not
    transmit"; ``vrt_tx`` prints "the board refused TXGO (code 8)"). The ring consumer and the sender share CPU 0.
``product.conf``
    No statistics, no net shell, no kernel shell (apps/stream_eth's idea; its ``CONFIG_APP_VRT_RAMFUNC`` (the
    sender in IRAM) is gone: group 0 is the transmit layout's 128 KiB and has none to spare).
``injector.conf``
    The transmit mode's injector (``tx tone``, ``tx inject``: packets made on the board, no host), with two
    receive buffers fewer (41) to make room. For a bench without a host; a TXGO is refused (TXAK code 8) in it.

Two modes, one subscriber
=========================

The control port is UDP 4992 (``CONFIG_APP_VRT_PORT``), one bind per address family, one datagram path
(``src/net.c``), one cookie protocol (``src/ctlproto.c``), and one subscriber for both directions.

- ``VRTS`` and the cookie (the handshake of ``vrt_udp``, ``vrt_tx``, the GNU Radio source, the Soapy module): the
  host is the subscriber, the receive mode starts and streams to it (``VRTK``). Nothing else needs to be sent.
- ``TXGO`` from the subscriber (with its cookie): the receive mode stops (the ring, the receive threads, the MAC
  has sent what it held), then the transmit run starts as in ``apps/txstream_eth``: ``TXAK``, the samples to UDP
  4994 through the receive hook, ``TXST`` statuses, ``TXEN``. The wire is unchanged (``doc/dev/txs.md``).
- The transmit run ends by ``TXEN``, by 150 ms without sample packets, by the deadman or by an error: if the
  subscription is still live (renewals every second), the board goes back to the receive mode by itself.
- ``VRTX``, five seconds without a renewal, or the loss of the address it was sent to end whatever runs (a
  transmit run drains first), and the board is idle.
- Another host: **busy, both ways** (user decision, 2026-11-29). While A is subscribed (receiving, or running its
  transmit run) a second socket B gets ``VRTB`` to its ``VRTS`` (as ``apps/stream_eth`` does), and the TXAK code 6
  ("not the subscriber", with a valid cookie) to its ``TXGO`` or ``TXEN``; its pings are ignored and its
  VITA commands may only ask for the state (ten answers a second in all). The explicit takeover ``VRTT`` keeps
  its meaning: a deliberate replacement of the subscriber, whatever it runs (a transmit run drains and the new
  subscriber's receive mode follows). ``vrt_tx`` subscribes (which starts the receive mode: it ignores the data
  packets that arrive until its ``TXGO`` stops them) and sends ``TXGO``; ``vrt_udp`` and ``vrt_tx`` are two
  sockets, so one cannot take the board while the other has it (``vrt_udp`` and ``vrt_tx`` say "busy" and exit 3).
- Arming (``tx arm``), the deadman, the RF limits and the budgets of the TX messages are as in ``txstream_eth``
  (``tx_net`` there, ``net.c`` and ``vrt_disp.c`` here). RF stays off unless ``vrt_tx --rf`` is armed by ``tx arm``.

The decisions of the port are plain C (``vrt_disp.c``: what a datagram is, who may do what), tested on the host
with fake effects (``tests/unit/vrt_49_2``); ``net.c`` is the effects.

The mode owner
==============

One thread, ``vrt_mode`` (``src/mode.c``, CPU 0, priority 5, stack in PSRAM), owns every transition. The control
code (``net.c``, the shell) reports facts (a subscriber came or went, the stream says its run ended, ``vrt rx
stop``) and asks (a transmit start); it never touches the ring, the receive threads or the DAC. The machine that
says what the owner does next is ``src/vrt_mode.c`` (plain C, on the host in ``tests/unit/vrt_49_2``): levels, not
edges, so the order of the events does not matter.

======  =====================================================  =====================
state   what runs                                              groups 1 and 2
======  =====================================================  =====================
idle    nothing                                                nobody's
rx      the ring (group 2), the consumer (CPU 0), the sender   the receive mode's
        (CPU 1), the staging cells (group 1)
tx      the DAC engine, the flip thread (CPU 1)                the DAC banks
======  =====================================================  =====================

- idle to rx: the library is up (``esp_sdr_init()`` and the first tune run once at boot, in this thread), the
  group 1 canary is filled, the consumer and the sender are created and pinned, the radio is enabled. Nothing of
  the receive mode's data survives a transmit run, everything is made again here.
- rx to tx: ``radio_enable(false)`` (the ring ends), both threads are joined (the sender waits for the MAC to
  return its frames), the ring must not be active, the control frames of the VITA acknowledges must be back, the
  canaries are checked; only then ``tx_stream_start()`` zeroes both groups. If the ring or a thread does not
  stop, groups 1 and 2 are not handed over and the run is refused (TXAK ``BUSY`` or ``NO_RESOURCE``).
- tx to rx: the stream is idle (the end of the run, its report), the receive mode's control slots are made afresh,
  the guard is checked, the receive mode is started again if the subscriber is still there.

The control frames: replies and statuses (``VRTC``, ``VRTK``, ``VRTB``, ``TXAK``, ``TXST``, ``TXPO``) go out from
six slots in group 3 (``net.c``), which both modes use. Only the VITA 49.2 acknowledges and the context packets
(up to 320 bytes) use the four slots of ``rx_send.c`` in group 1 (the receive mode's data); a command is executed
in the receive mode only (``rx_cmd()`` under ``mode_rx_enter()``, which the owner waits for before a switch), in
any other mode it is counted ("not in the receive mode") and not answered. The slots in group 1 are zeroed at boot,
at each receive start and after each transmit run.

Memory and cores
================

Layout (``CONFIG_ESP_SDR_S31_HDX``, ``doc/dev/code-placement.md``, "Receive mode data"): group 0 the image, group 1
the receive mode's data (the category ``RXMODE`` of ``esp_sdr_place.h``) and a DAC bank, group 2 the ring and the
other DAC bank, group 3 the stacks, pools and the guard. Cold data and the stacks of threads that are not hot are in
PSRAM: the control thread's stack (4 KB) and its dispatcher state with the queue's buffer (``cold`` in ``net.c``,
the VITA commands' packets in ``rx_ctl.c``), the mode owner's stack; the shell's output buffer is in LP RAM
(``hdx_lpram.ld``). Hot and DMA stay internal: the ring consumer, the sender and the frames (group 1), the receive
buffers, descriptors and slots, the status thread, the flip thread and everything CPU 1 touches (CPU 1 never touches
PSRAM). ``vrt_cells_push()`` and its checksum copy are in flash (``CONFIG_APP_VRT_RX_IRAM`` puts them in IRAM, 1 KB
of group 0), measured clean at 40 MS/s.

Cores: the ring consumer on CPU 0 and the sender on CPU 1 in the receive mode (``CONFIG_APP_VRT_RX_CPU``,
``CONFIG_APP_VRT_SENDER_CPU``); the flip thread on CPU 1 in a transmit run, where the receive threads do not exist.
The network, the control, the status and the owner threads are on CPU 0 only (``SCHED_CPU_MASK_PIN_ONLY``,
``IPI_OPTIMIZE``: a wakeup never sends CPU 1 an interrupt).

The network, one MAC for two jobs (``prj.conf``): 43 receive buffers (group 3: 16 for the MAC's descriptors, 25 held
by a transmit run, 2 for the stack), 16 transmit descriptors (apps/stream_eth has 64: the receive stream was clean
with 16 up to 40 MS/s, no descriptor waits, no MAC underflows), ``ETH_DWMAC_RX_FAST`` for the transmit mode's hook
(UDP 4994 in the interrupt) and ``ETH_DWMAC_TX_FAST`` for the receive stream's prepared frames and the replies. The
boot-only PSRAM, PMU and logging code is in flash (``CONFIG_ESP32S31_INIT_CODE_IN_FLASH``,
``CONFIG_ESP32S31_LOG_CODE_IN_FLASH``). Numbers of the default image, ``scripts/tcm_groups.py --hdx``: group 0
122,868 of 131,072 B (libc arena 8,192 B), group 1 61,952 B, group 2 131,072 B, group 3 109,312 B (guard of 64 B at
its foot, 1,200 B free tail), PSRAM 16,256 B of stacks and the 1 MiB heap region, LP RAM 548 B; onecore: group 0
94,844 B, group 3 94,944 B.

Shell on the UART
=================

``vrt status``
    The mode, the subscriber, the stream's counters, the control path's.
``vrt mode``
    The mode machine (starts, stops, runs, failures), the ownership register, the canary checks, the switch times of
    the last receive start and transmit run, the receive path.
``vrt check``
    The canaries now: the guard at group 3's foot, and in the receive mode the range of group 1 above the
    receive data.
``vrt rx start|stop``
    The receive mode may exist (it runs while a subscriber is there); stop ends it now. The subscriber stays, a
    transmit run is still possible.
``vrt mtu [bytes]``
    The IP packet size of the receive stream (default 1492, ``CONFIG_APP_VRT_MTU_CAP``).
``tx ...``
    The transmit mode's commands (``tx boot``, ``tx init``, ``tx net``, ``tx arm``, ``tx stat``, ``tx stop``,
    ``tx tone`` in the injector build, ...) as in ``apps/txstream_eth/README.rst``. ``tx tone`` goes through the
    mode owner too. ``tx init`` is refused while the receive mode runs (it retunes the radio).

Not carried over from ``apps/stream_eth``: the CPU load measurement (``stream status``'s "CPU free", two
spinning threads: group 3 has no room for their stacks and they would starve the idle thread the receive interrupt
rides on) and ``stream bench``.

Switch times and tests
======================

See "Measured" below for the numbers. ``apps/vrt_49_2/tools/hdx_cycle.py`` is the one-socket test: it subscribes,
counts the data packets and their continuity (the 4 bit packet count), asks for a transmit run (``TXGO``, RF off, no
sample packets, ended by ``TXEN`` or by itself) and sees the stream come back on the same subscription, N times.
The old host tools are the other tests: ``vrt_udp`` (``apps/stream_eth/tools``) and ``vrt_tx``
(``apps/txstream_eth/tools``) work unchanged against this image.

Unit tests (native_sim): ``tests/unit/vrt_49_2`` (the mode machine and the dispatcher with two hosts), and the suites
``tests/unit/vrt_eth`` and ``tests/unit/txs`` have a scenario each (``.vrt_49_2``) that runs them against this app's
copies of the plain C files.

What came from where
====================

==========================  ==============================================================================
``src/``                    from
==========================  ==============================================================================
``ctlproto.c/.h``, ``peer.h``  ``apps/stream_eth/src`` (``ctl_proto_cookie_ok()`` exported, was ``tx_net.c``'s copy)
``netframe.c/.h``           ``apps/stream_eth/src``
``vrt_pkt.c/.h``           ``apps/stream_eth/src``
``vrt_cells.c/.h``         ``apps/stream_eth/src``
``rx_radio.c``             ``stream_eth/radio.c`` (via the phase 0 spike): threads only in the receive mode
``rx_send.c``              ``stream_eth/txpath.c``: the sender, group 1, no benchmark; ``txpath_*`` is ``rxs_*``
``rx_ctl.c``               ``stream_eth/ctl.c``: the VITA commands and the context packet, no port, no thread
``tx_stream.c/.h``         ``apps/txstream_eth/src``
``tx_boot.c/.h``           ``txstream_eth/src``
``tx_shell.c/.h``          ``txstream_eth/src``: ``tx tone`` through the mode owner
``tx_inject.c/.h``         ``txstream_eth/src``
``tx_sess.c/.h``           ``txstream_eth/src``: ``-ENOTSUP`` is the TXAK code 8
``tx_proto.h``             ``txstream_eth/src``: ``TXP_UNSUPPORTED``
``tx_filter.h``, ``tx_hold.h``, ``tx_tone.c/.h``, ``tx_tone_gen.h``   ``txstream_eth/src``
``net.c/.h``               ``txstream_eth/tx_net.c`` (the hook, slots, statuses, run, arming) and ``stream_eth/ctl.c``
                           (the port, the subscriber's effects), one receive path
``vrt_disp.c/.h``          new: the dispatcher of both ``handle()``s as plain C
``vrt_mode.c/.h``          new: the mode machine
``mode.c/.h``              ``hdx_spike``'s ``hdx.c`` (phase 0): the mode owner thread
``shell.c``                ``stream_eth/shell.c`` (``vrt``) and ``hdx_spike``'s ``hdx`` command
``main.c``, ``Kconfig``, ``prj.conf``, ``place.h``, ``boards/``, ``ram_netbuf.ld``, ``*.conf``   both apps and the spike
==========================  ==============================================================================

Not here yet
============

The host side is unchanged (Soapy module detection of the half duplex board, a regression test on the board, the
removal of ``apps/stream_eth`` and ``apps/txstream_eth``) and so is RF: no transmit run with ``--rf`` was made
with this image (the radio chain after an RF run and the retune of the next receive start are by reading only).

Measured
========

s31-cb1, 2026-11-29, RF off throughout (no ``--rf``, no ``tx arm``), host on the same link (IPv6 link-local), one
boot with the default image, the console captured, ``vrt status``/``vrt mode``/``vrt check`` before, in and after.

- Receive alone, 30 s, ``vrt_udp``: 20 MS/s 845,686 packets, 600,437,060 samples, 0 lost on the network, 0 dropped
  by the board; 40 MS/s 1,692,376 packets, 1,201,586,960 samples, 0 lost, one packet flagged by the board (the first of
  a run, 0 samples), as ``apps/stream_eth`` has it. Descriptor waits 0, MAC underflows 0 with 16 transmit descriptors.
- Transmit, ``vrt_tx --source board --fmt iq8 --rate 20 --seconds 20 --verify``, five runs each followed by a
  10 s receive run of ``vrt_udp`` (20 MS/s, 0 lost in all five): three runs clean, two with 2 underruns, 702 words late
  and 1 resync (one packet, mid-run at 11 s and 19 s: not at a switch); the bank read back 0 wrong words in every
  run (11 runs in the boot). A control of eight ``vrt_tx`` runs back to back on the same image: 8 clean. An
  occasional mid-run underrun is also in the phase 0 numbers of the plain ``txstream_eth`` (2 of 8 runs unclean).
- One socket, ``tools/hdx_cycle.py``, five cycles (subscribe, receive, ``TXGO`` without samples, ended by ``TXEN`` or
  by 150 ms without packets, the stream back on the same subscription): every cycle clean, 0 data packets while the
  run goes on, the stream back 346 to 377 ms after the ``TXGO`` (the run is about 330 ms), about 85,000 packets of each
  3 s receive after it without a jump of the packet count. Twelve cycles in an earlier boot likewise.
- Two sockets: ``vrt_udp`` receiving 20 s (0 lost) while ``vrt_tx`` asked: "another host has the stream or the board
  is busy" (exit 3). ``vrt_tx`` running 15 s (clean) while ``vrt_udp`` asked: VRTB, "another host has the stream" (exit 3).
- Switch times (board stamps, ``vrt mode``, the log's "tx up" and "rx up" lines): ``TXGO`` to the receive mode quiet
  1.8 to 1.9 ms with the ring running (0.05 ms when it was not), to the engine playing 4.6 to 5.7 ms, to the first
  whole-group flip 6.3 to 7.4 ms. The end of a run to the receive mode back: canary fill 0.44 ms, the two threads
  0.13 ms, the ring enabled and the radio retuned (``have.valid`` is cleared at each receive start) 16 to 23 ms, once 160 ms
  (the library's retune), the first ring node 2.2 ms after that, the first frame 0.3 ms after the first node.
- The diag16 phase search wanted a retry ("no clean sampling phase", then 0.9 s to the first node) once in about 70
  receive starts.
- Canaries: 63 checks (the foot of group 3, group 1 above the receive data after each stop) in the boot, 0 words
  changed; ``vrt check`` 0, ``tx boot`` PASS (``tx boot`` needs the stream idle). ``tcm_groups.py --hdx`` PASS.
- One core (onecore.conf): receive 20 MS/s 10 s clean, a ``TXGO`` is answered with code 8, ``vrt_tx`` prints "the
  board refused TXGO (code 8)", the log says "this image does not transmit".
- The injector build: ``tx tone 20 3 verify 1`` through the mode owner starts and ends (the receive mode comes back at
  the next subscription, 0 words changed), the injector itself makes 9 to 12 Mwords/s (the old injector build was not
  compared) and so runs at 20 MS/s with underruns.

Group numbers (``scripts/tcm_groups.py --hdx``): group 0 122,868 of 131,072 B (arena 8,192 B), group 1 61,952 B,
group 2 131,072 B, group 3 109,312 B (guard 64 B at the foot, free tail 1,200 B), PSRAM 16,256 B of stacks plus the heap
region, LP RAM 548 B. Injector: arena 7,936 B. onecore: group 0 94,844 B, group 3 94,944 B.
