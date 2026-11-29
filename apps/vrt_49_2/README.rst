ESP-SDR half duplex VITA 49.2 over Ethernet
###########################################

The ESP32-S31-Function-CoreBoard-1 as one VITA 49.2 radio on the gigabit Ethernet: gapless I/Q from the diag16 ring to
a host (the receive mode: up to 40 MS/s with 8 bit items, or 80 MS/s with 4+4 bit items (see "Receive at 80 MS/s"
below; 80 MS/s needs the SMP image, the one core image does not offer it), ``vrt_udp``, GNU Radio, gqrx) and the DAC streamed by whole-group
ownership flips from the host (the transmit mode: 20 or 40 MS/s, ``vrt_tx``), one at a time, in one image, on one UDP
port (4992) with one subscriber. It replaces the two apps it was built from, the receive-only ``stream_eth`` and
the transmit-only ``txstream_eth``: their host tools, their reference pages and their plain C files are here
(``tools/``, ``doc/``, ``src/``), and "History" below says where each part went.

App type: radio interface (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

Build and flash (from the workspace root)::

    west build -p -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/vrt_49_2
    west flash

The image boots through MCUboot (sysbuild, ``sysbuild.conf``): ``west flash`` writes MCUboot at 0x2000 and the signed image
into slot 0 at 0x20000 (the release's ``merged.bin`` holds both, to write at 0x0). The flash layout and MCUboot's
trimmed configuration are ``apps/multiapp``'s (``sysbuild.cmake``, ``boards/``): Espressif's 8 MB table, two 3840 KiB
slots, MCUboot in 56 KB, ED25519. The image is signed with MCUboot's public development key (``root-ed25519.pem``
in its tree) unless ``-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>`` names another; any image signed with that key is
accepted by this bootloader. The app has no update path of its own (no USB device, no MCUmgr, no image
confirmation): a new image is flashed again, ``west dfu`` does not apply, and slot 1 stays empty. Before every software reset
``lib/app_common/src/reboot_s31.c`` (``sys_arch_reboot()`` wrapped at link time, ``sources.cmake``) stops what writes or owns memory,
because the reset resets the two CPUs only and MCUboot's second stage is loaded by the ROM into TCM groups 1 to 3
(data from 0x2F03F250, code from 0x2F05AB00 to 0x2F065142, the code that loads the image up to 0x2F0785B0): the receive ring's PARLIO and GDMA, the
dump engine, the DAC reader and the group ownership register (``esp_sdr_s31_halt()``, which also stalls the other core), and the
Ethernet MAC's DMA, whose descriptors and receive buffers are in group 3 (``net_buf_data_rx_bufs`` at 0x2F061A40,
``dwmac_rx_descs`` at 0x2F0772B0 in the default image). Board-verified on 2026-12-01: ``kernel reboot cold`` runs MCUboot again
(``doc/dev/testing-regression.md``, "Reset through MCUboot"). A hardware or watchdog reset runs no software and can
still hit a running DMA. ``CONFIG_ESP32S31_LOG_CODE_IN_FLASH`` of ``prj.conf`` does not apply under MCUboot (the fork's S31 Kconfig
depends on ``!BOOTLOADER_MCUBOOT``: Kconfig warns, the build goes on, and the logging code stays in IRAM, 4.2 KB of group 0);
``CONFIG_ESP32S31_INIT_CODE_IN_FLASH`` does. The image still fits group 0 (120188 B of 131072, libc arena 10880 B; without MCUboot: 124028 B,
arena 7040 B). The hardware
regression test ``tests/regression/vrt_49_2`` builds this image the same way (sysbuild, MCUboot) and, besides the radio cases,
resets the board with ``kernel reboot cold`` idle, while receiving and while transmitting and checks that it comes back
through MCUboot. Without ``--sysbuild`` the image is built without MCUboot (the ROM starts it directly); no scenario does that now.

The link runs ``scripts/tcm_groups.py --hdx`` (a post-link target of the app): it fails the build when groups 1
and 2 hold anything but the receive mode's data and the ring, when the library's objects are not where they belong,
or when the guard at the foot of group 3 is not there. Variants (``west build ... -- -Dvrt_49_2_EXTRA_CONF_FILE=onecore.conf``,
``sample.yaml``; under sysbuild the app's options carry its name as a prefix):

``onecore.conf``
    One core, receive only. The transmit mode needs two (the flip thread owns CPU 1, the network and the status
    thread CPU 0: ``k_thread_cpu_pin``, ``CONFIG_SMP`` and the CPU mask), and the half duplex layout's DAC banks
    are the only reason for the layout's groups. ``CONFIG_APP_VRT_TX`` depends on ``SMP``, so none of the transmit
    mode is built and a TXGO is answered with the TXAK code 8 (``TXP_UNSUPPORTED``, "this image does not
    transmit"; ``vrt_tx`` prints "the board refused TXGO (code 8)"). The ring consumer and the sender share CPU 0.
    It does not offer 80 MS/s (``CONFIG_APP_VRT_RX80=n``: one core drops about 21 % of the samples at that rate, see
    "Receive at 80 MS/s"): the rate and a host's dry run for it are refused, as in any image built without the mode;
    80 MS/s needs the SMP image.
``product.conf``
    No statistics, no net shell, no kernel shell (the receive-only image's idea; its ``CONFIG_APP_VRT_RAMFUNC`` (the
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
  has sent what it held), then the transmit run starts as the transmit-only image did: ``TXAK``, the samples to UDP
  4994 through the receive hook, ``TXST`` statuses, ``TXEN``. The wire is unchanged (``doc/dev/txs.md``).
- The transmit run ends by ``TXEN``, by the deadman or by an error, by 150 ms with no sample packet at all after
  the start (``PRE_WAIT_MS``, ``tx_stream.c``), or, once it plays, by 200 ms without data (the hang rule, drained to
  zeros): if the subscription is still live (renewals every second), the board goes back to the receive mode by
  itself.
- ``VRTX``, five seconds without a renewal, or the loss of the address it was sent to end whatever runs (a
  transmit run drains first), and the board is idle.
- Another host: **busy, both ways** (user decision, 2026-11-29). While A is subscribed (receiving, or running its
  transmit run) a second socket B gets ``VRTB`` to its ``VRTS`` (as the receive-only image did), and the TXAK code 6
  ("not the subscriber", with a valid cookie) to its ``TXGO`` or ``TXEN``; its pings are ignored and its
  VITA 49.2 commands may only ask for the state (ten answers a second in all). The explicit takeover ``VRTT`` keeps
  its meaning: a deliberate replacement of the subscriber, whatever it runs (a transmit run drains and the new
  subscriber's receive mode follows). ``vrt_tx`` subscribes (which starts the receive mode: it ignores the data
  packets that arrive until its ``TXGO`` stops them) and sends ``TXGO``; ``vrt_udp`` and ``vrt_tx`` are two
  sockets, so one cannot take the board while the other has it (``vrt_udp`` and ``vrt_tx`` say "busy" and exit 3).
- Arming (``tx arm``), the deadman, the RF limits and the budgets of the TX messages are those of the transmit-only image
  (``net.c`` and ``vrt_disp.c`` here). RF stays off unless ``vrt_tx --rf`` is armed by ``tx arm``.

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
tx      the dump engine, the flip thread (CPU 1)               the DAC banks
======  =====================================================  =====================

- idle to rx: the library is up (``esp_sdr_init()`` and the first tune run once at boot, in this thread), the
  group 1 canary is filled, the consumer and the sender are created and pinned, the radio is enabled. Nothing of
  the receive mode's data survives a transmit run, everything is made again here.
- rx to tx: ``radio_enable(false)`` (the ring ends), both threads are joined, the ring must not be active, and the
  MAC must have completed every frame of the sender (the in-flight count of the sender is not forced to zero) and
  every context frame in a group 1 slot; the canaries are checked; only then ``tx_stream_start()`` zeroes both
  groups. If any of it does not hold, groups 1 and 2 are not handed over: the run is refused (TXAK ``BUSY``), the
  receive mode is shown as ``rx`` but flagged "not running (being stopped)" in ``vrt mode``, and the owner tries
  the stop again every second; when it works the receive mode is started afresh if it is still wanted, else the
  board is idle. A start that fails part way ends what it started (a receive thread never outlives it in an idle
  board).
- tx to rx: the stream is idle (the end of the run, its report), the receive mode's context slots are made afresh,
  the guard is checked, the receive mode is started again if the subscriber is still there. If the stream is still
  active two seconds after its report, nothing is written to groups 1 and 2 and the owner tries again every
  second (the board stays in the transmit mode).

The control thread (``vrt_ctl``) waits for the owner while a ``TXGO`` is switching the mode (about 6 ms when
nothing is wrong, the owner's own timeouts of 3 s per thread join and 2 s for the stream when something is): in that
time the datagrams queue (eight deep), the subscriber's renewals are handled afterwards and the 5 s silence rule
counts from the last one handled. A wait of 15 s cancels the request (``TXAK`` "no resource") unless the owner has
begun the run, which it is then waited for.

Replies and statuses (``VRTC``, ``VRTK``, ``VRTB``, ``TXAK``, ``TXST``, ``TXPO``) and the acknowledges of VITA 49.2
commands go out from six slots in group 3 (``net.c``, body 96 bytes), which both modes use; the longest
acknowledge the module makes (both UUIDs, every field refused) is 84 bytes, a status 76, a plain query
acknowledge 52 (``tests/unit/vrt_49_2``). The four slots of ``rx_send.c`` in group 1 (the receive mode's data) hold
only the sender's context packets (up to 320 bytes) and exist in the receive mode only.

VITA 49.2 command packets (``src/vrt_cmd.c``, plain C): a query of the state (what the Soapy module's open probe
sends: query-state alone, no settings) is answered in every mode, from any host, within its budget of two a
second per source and ten in all (the subscriber's are not counted), as the receive-only image did. The
subscriber's settings are changed in the receive mode only (``mode_rx_enter()``, which the owner waits for before a
switch); at any other time, in a transmit run or with the receive mode off, the execution acknowledge says "field
not executed" (``VRT_WEF_FIELD_NOT_EXECUTED``) for each field of the command, if it asked for an answer. The
slots in group 1 are zeroed at boot, at each receive start and after each transmit run.

Memory and cores
================

Layout (``CONFIG_ESP_SDR_S31_HDX``, ``doc/dev/code-placement.md``, "Receive mode data"): group 0 the image, group 1
the receive mode's data (the category ``RXMODE`` of ``esp_sdr_place.h``) and a DAC bank, group 2 the ring and the
other DAC bank, group 3 the stacks, pools and the guard. Cold data and the stacks of threads that are not hot are in
PSRAM: the control thread's stack (4 KB) and its dispatcher state with the queue's buffer (``cold`` in ``net.c``,
the VITA 49.2 commands' packets in ``rx_ctl.c``), the mode owner's stack; the shell's output buffer is in LP RAM
(``hdx_lpram.ld``). Hot and DMA stay internal: the ring consumer, the sender and the frames (group 1), the receive
buffers, descriptors and slots, the status thread, the flip thread and everything CPU 1 touches (CPU 1 never touches
PSRAM). ``vrt_cells_push()`` and its checksum copy are in flash (``CONFIG_APP_VRT_RX_IRAM`` puts them in IRAM, 1 KB
of group 0), measured clean at 40 MS/s.

Cores: the ring consumer on CPU 0 and the sender on CPU 1 in the receive mode (``CONFIG_APP_VRT_RX_CPU``,
``CONFIG_APP_VRT_SENDER_CPU``); the flip thread on CPU 1 in a transmit run, where the receive threads do not exist.
The network, the control, the status and the owner threads are on CPU 0 only (``SCHED_CPU_MASK_PIN_ONLY``,
``IPI_OPTIMIZE``: a wakeup never sends CPU 1 an interrupt).

The network, one MAC for two jobs (``prj.conf``): 43 receive buffers (group 3: 16 for the MAC's descriptors, 25 held
by a transmit run, 2 for the stack), 16 transmit descriptors (the receive-only image had 64: the receive stream was clean
with 16 up to 40 MS/s, no descriptor waits, no MAC underflows), ``ETH_DWMAC_RX_FAST`` for the transmit mode's hook
(UDP 4994 in the interrupt) and ``ETH_DWMAC_TX_FAST`` for the receive stream's prepared frames and the replies. The
boot-only PSRAM and PMU code is in flash (``CONFIG_ESP32S31_INIT_CODE_IN_FLASH``; the logging code too,
``CONFIG_ESP32S31_LOG_CODE_IN_FLASH``, in an image without MCUboot only: it does not apply under MCUboot, see the build and flash
commands at the top of this page). Numbers of the default image, ``scripts/tcm_groups.py --hdx``, without MCUboot: group 0 124,028 of 131,072 B
(libc arena 7,040 B), group 1 76,352 B, group 2 131,072 B, group 3 109,872 B (guard of 64 B at its foot), PSRAM 1,119,504 B
(stacks and the 1 MiB heap region), LP RAM 548 B; onecore: group 0 95,100 B, group 1 61,888 B, group 3 95,040 B. With MCUboot
group 0 holds 120,188 B (libc arena 10,880 B) and the others are the same.

Receive at 80 MS/s, 4+4 bit items
=================================

This section is on the page `Receive at 80 MS/s, 4+4 bit items <../../doc/apps/vrt_49_2/receive-80.md>`__.

Shell on the UART
=================

This section is on the page `Shell on the UART <../../doc/apps/vrt_49_2/shell.md>`__.

Host tools and tests
====================

The host tools are plain C (gcc, libc, libm, pthreads; ``vrt_udp`` and ``vrt_fake`` compile libvrt's sources in), in
``tools/``, with the same wire as before:

- ``vrt_udp.c``: the receiver (settings, the 5 s renewals, gaps filled with zeros, loss counted; build line in its
  header, usage in ``doc/receive-tools.rst``), ``vrt_udp.py`` for a few MS/s, ``vrt_fake.c``, a stand-in board on the loopback
  for ``tests/host/vrt_49_2/loopback_rx.sh``.
- ``vrt_tx.c``: the sender (credit paced, ``--source board`` plays the board's own tone, ``--verify``), ``tx_fake.c``,
  a stand-in board (its unit test ``test_tx.c`` is in ``tests/host/vrt_49_2/``);
  ``tx_core.h``, ``tx_pace.h``, ``tx_src.h``, ``tx_board.h``, ``tx_check.h`` are the shared core (the Soapy module
  includes ``tx_core.h``). ``make -C apps/vrt_49_2/tools OUT=<dir> all`` builds ``vrt_tx`` and ``tx_fake``,
  ``make -C tests/host/vrt_49_2 OUT=<dir> test`` runs ``test_tx`` under the sanitizers and ``loopback_tx.sh``;
  ``make -C apps/vrt_49_2/tools ... rx`` builds ``vrt_udp`` and ``vrt_fake`` (``LIBVRT=<libvrt directory>``).
- ``hdx_cycle.py``: the one-socket test of the switch: it subscribes, counts the data packets and their continuity (the
  4 bit packet count), asks for a transmit run (``TXGO``, RF off, no sample packets, ended by ``TXEN`` or by itself) and
  sees the stream come back on the same subscription, N times.
- ``gen_tone_table.py`` makes ``src/tx_tone_gen.h``; ``gnuradio/`` has the GNU Radio source of the receive stream and
  its self tests.
- The SoapySDR module (``apps/osmosdr/soapy``) drives this image as one device with a receive and a transmit stream.

Tests: ``tests/unit/vrt_49_2`` (the mode machine, the dispatcher with two hosts and the command packets, native_sim),
the suites ``tests/unit/vrt_eth`` and ``tests/unit/txs`` (this app's plain C files), the loopback suite of the Soapy
module (``apps/osmosdr/soapy/tests/loopback_test.sh``, no board), and ``tests/regression/vrt_49_2`` on the board
(``doc/dev/testing.md``, "vrt_49_2"): receive 20 MS/s, the transmit cases of ``vrt_tx`` and of the Soapy module, the one
socket receive/transmit/receive cycles, the busy cases both ways, the probe and the half duplex flows of the module.

History: what came from where
==============================

The receive-only ``apps/stream_eth`` and the transmit-only ``apps/txstream_eth`` were replaced by this app on
2026-11-29 (they are in the git history before it); their files, new <- old:

- ``ctlproto.c/.h``, ``peer.h``, ``netframe.c/.h``, ``vrt_pkt.c/.h``, ``vrt_cells.c/.h`` <- ``apps/stream_eth/src``
  (``ctl_proto_cookie_ok()`` of ``ctlproto.c`` is exported: it was a second copy in ``tx_net.c``).
- ``rx_radio.c`` <- ``stream_eth/radio.c`` (via the phase 0 spike): the ring consumer is a thread of the receive mode.
- ``rx_send.c`` <- ``stream_eth/txpath.c``: the sender, its data in group 1, no benchmark; ``txpath_*`` is ``rxs_*``.
- ``vrt_cmd.c/.h`` <- ``stream_eth/ctl.c`` as plain C: the VITA 49.2 commands, the acknowledges, the context packet;
  ``rx_ctl.c`` is the radio and the mode gate behind it.
- ``shell.c`` (``vrt``) <- ``stream_eth/shell.c`` and the spike's ``hdx`` command.
- ``tx_stream.c/.h``, ``tx_boot.c/.h``, ``tx_shell.c/.h`` (``tx tone`` through the mode owner, ``tx init`` held),
  ``tx_inject.c/.h``, ``tx_sess.c/.h`` (the ``supported`` op, ``-ENOTSUP`` is the TXAK code 8), ``tx_proto.h``
  (``TXP_UNSUPPORTED``), ``tx_filter.h``, ``tx_hold.h``, ``tx_tone.c/.h``, ``tx_tone_gen.h`` <- ``apps/txstream_eth/src``.
- ``net.c/.h`` <- ``txstream_eth/tx_net.c`` (the hook, slots, statuses, run, arming) and ``stream_eth/ctl.c`` (the port,
  the subscriber's effects): one receive path.
- ``vrt_disp.c/.h``: new, the dispatcher of both old ``handle()`` functions as plain C.
- ``vrt_mode.c/.h``: new, the mode machine. ``mode.c/.h`` <- the spike's ``hdx.c``: the one mode owner thread.
- ``main.c``, ``Kconfig`` (``APP_VRT_*``), ``prj.conf`` (the spike's), ``place.h`` (the transmit-only image's plus the receive
  mode's), the overlay, ``ram_netbuf.ld``, ``hdx_lpram.ld``, ``product.conf``, ``onecore.conf``, ``injector.conf``
  <- both apps and the spike.

Not here yet
============

RF: no transmit run with ``--rf`` was made with this image (RF is off in every test), so the radio chain after
an RF run and the retune of the next receive start are by reading only.

Measured
========

s31-cb1, 2026-11-29, RF off throughout (no ``--rf``, no ``tx arm``), host on the same link (IPv6 link-local), one
boot with the default image, the console captured, ``vrt status``/``vrt mode``/``vrt check`` before, in and after.

- Receive alone, 30 s, ``vrt_udp``: 20 MS/s 845,686 packets, 600,437,060 samples, 0 lost on the network, 0 dropped
  by the board; 40 MS/s 1,692,376 packets, 1,201,586,960 samples, 0 lost, one packet flagged by the board (the first of
  a run, 0 samples), as the receive-only image had it. Descriptor waits 0, MAC underflows 0 with 16 transmit descriptors.
- Transmit, ``vrt_tx --source board --fmt iq8 --rate 20 --seconds 20 --verify``, five runs each followed by a
  10 s receive run of ``vrt_udp`` (20 MS/s, 0 lost in all five): three runs clean, two with 2 underruns, 702 words late
  and 1 resync (one packet, mid-run at 11 s and 19 s: not at a switch); the bank read back 0 wrong words in every
  run (11 runs in the boot). A control of eight ``vrt_tx`` runs back to back on the same image: 8 clean. An
  occasional mid-run underrun is also in the phase 0 numbers of the plain transmit-only image (2 of 8 runs unclean).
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

After the review fixes (the query-state answer in every mode, the strict drain, the owner's recovery; one more
boot, RF off): receive alone 30 s at 20 MS/s 847,660 packets and at 40 MS/s 1,691,461 packets, 0 lost; two
``vrt_tx`` runs of 20 s with a 10 s receive run after each (receive 0 lost; the transmit runs clean and with one
late burst mid-run); ``hdx_cycle.py`` five cycles CLEAN (0 lost, the stream back 347 to 377 ms after the ``TXGO``); the
two-socket cases busy both ways again; the Soapy module's open probe (``SoapySDRUtil --probe="driver=esdr,vrt=..."``,
query-state alone, three attempts of 500 ms) answered by the idle board, by one that another host receives from
and by one in another host's transmit run ("esdr: vrt using IPv6", 4 state answers, 0 beyond the budget); 43
canary checks and ``vrt check`` 0 words changed, ``tx boot`` PASS. One core: ``vrt_tx`` with and without ``--rf``
is refused at once with code 8 ("the board refused TXGO (code 8)", no waiting for an arming).

Group numbers (``scripts/tcm_groups.py --hdx``): group 0 122,868 of 131,072 B (arena 8,192 B), group 1 61,952 B,
group 2 131,072 B, group 3 109,408 B (guard 64 B at the foot, free tail 1,104 B), PSRAM 16,256 B of stacks plus the heap
region, LP RAM 548 B. Injector: arena 7,936 B. onecore: group 0 94,844 B, group 3 94,944 B.
