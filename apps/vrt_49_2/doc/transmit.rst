.. SPDX-License-Identifier: GPL-3.0-or-later

########################################################
The transmit path of apps/vrt_49_2 (former txstream_eth)
########################################################

.. nav-start

Previous: `The receive path of apps/vrt_49_2 (former stream_eth) <receive.rst>`__ · Up: `vrt_49_2 reference <../../../doc/apps/vrt_49_2/index.md>`__ · Next: `The receive path of apps/vrt_49_2: host tool and tests <receive-tools.rst>`__

.. nav-end

The reference of the transmit path of the ESP32-S31 image and of the ``tx`` shell commands: the DAC stream, the
memory layout, each command and a first test. Read it to drive or debug transmit. The build, the variants and the
one control port are in the `README <../README.rst>`__ and `the control port <../../../doc/apps/vrt_49_2/internals.md#the-control-port-two-modes-one-subscriber>`__.

Overview
========

The S31 DAC streamed by whole-group ownership flips on CPU 1, fed over UDP by ``vrt_tx``
(``tools/vrt_tx.c``; control on port 4992, samples on port 4994, ``../src/net.c``, protocol in
``doc/dev/txs.md``) or, with ``CONFIG_APP_VRT_TX_INJECT`` (``-Dvrt_49_2_EXTRA_CONF_FILE=injector.conf``), by a tone
from an injector thread that stands in for the network, in the transmit memory layout
(``CONFIG_ESP_SDR_S31_TXMEM``: TCM groups 1 and 2 the DAC banks, image in group 0, buffers, heaps
and stacks in group 3), with the gigabit Ethernet up (DHCP, IPv6). The flip thread is in
``src/tx_stream.c``, the injector in ``src/tx_inject.c``, the signal in ``src/tx_tone.c``; the
position model, the flip schedule, the jitter cursor and the credits are the txs module
(``lib/esp_sdr/src/txs``, ``doc/dev/txs.md``). The main thread is the stream's control thread: it
turns the chain on and off (on one thread, the library's lock needs it) and prints the report.

Build
=====

From the workspace root::

    west build -p -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/vrt_49_2
    # the injector variant: add  -- -Dvrt_49_2_EXTRA_CONF_FILE=injector.conf

The link runs ``scripts/tcm_groups.py --hdx`` itself (``../README.rst``).

Memory
======

The image and the hot data are in the TCM (group 0 the image, group 3 the buffers; groups 1 and 2 are the
DAC banks). The 16 MB PSRAM is on, 250 MHz from the MPLL at 500 MHz, and holds the stacks of the threads with slack
(main, the work queue, the log, the shell, network management and the receive thread of the stack, ``vrt_ctl``); in
the transmit-only image the LP RAM held the control thread's state and counters (in the merged image they are in PSRAM). That freed group 3 for receive buffers: 43 of them, the stream
holds 25 (``src/tx_hold.h``), the credit depth is 19 packets (13338 words 8+8 bit). Receive buffers and descriptors,
interrupt stacks, the flip and status threads and everything CPU 1 touches stay internal; CPU 1 never touches PSRAM.
The boot-only PSRAM and PMU init code runs from flash (``CONFIG_ESP32S31_INIT_CODE_IN_FLASH`` of the fork's S31 linker
script: 3.8 KB more of group 0 for the libc arena). The logging code would too (``CONFIG_ESP32S31_LOG_CODE_IN_FLASH``, another
4.2 KB), but that option does not apply to an image that boots through MCUboot (it depends on ``!BOOTLOADER_MCUBOOT``): the
sysbuild image keeps the logging code in IRAM (an image built without MCUboot has both).
``main()`` logs once the PSRAM size, speed and init time and the PLL-derived clocks (MPLL, the EMAC reference,
PLL_F80M, CPLL); ``tx boot`` prints them again. ``doc/dev/txs.md``, "Memory tiers".

The half duplex layout (``CONFIG_ESP_SDR_S31_HDX``, ``doc/dev/txs.md``, "Half duplex layout") is ``prj.conf``'s, not an option:
the diag16 ring in group 2 and the region of a receive mode's data in group 1. The ``scripts/tcm_groups.py --hdx`` check runs
after the link (``../README.rst``), and ``tx boot`` and ``tx init`` check the layout at run time with the canary of the groups.

Shell on the UART
=================

``tx tone`` and ``tx inject`` need the injector build (``-Dvrt_49_2_EXTRA_CONF_FILE=injector.conf``); the default image says
so and does nothing (it used to print ``start failed: -134``).

``tx boot``
    Ownership register, ``dump_ready``, addresses and groups of the image, heaps, receive buffer,
    interrupt and thread stacks; the layout checks of ``scripts/tcm_groups.py --tx`` at run time;
    the canary of groups 1 and 2 and the free tail of group 3 over 200 ms (in the half duplex layout: the
    guard at the foot of group 3 and the free tail; groups 1 and 2 are the receive mode's and the ring's).
``tx init [MHz]``
    ``esp_sdr_init()`` and the first tune (2437, exactly this MHz, LO offset 0): the ownership register before and after each,
    the MAC's counters around it, the canary, the time. A failing tune leaves the board counted as
    not tuned (``tx tone`` refuses until a tune succeeds).
    The frequency is the carrier of every transmit run after it: each receive start tunes the LO to the receive
    frequency, so the mode owner puts it back to this one before a run starts (not when the LO is there already, and
    again after a retune that said out of window). On cb1 (2026-12-07) that retune took 9 to 10 ms,
    and TXGO to TXAK went from 3.0 to 3.1 ms (carrier already tuned) to 11.8 to 13.1 ms (from 2412 to 2450 or
    2480 MHz, six cycles each); a different MHz also recalibrates the receiver. The RF gate (``tx tone ... rf``, a network run with RF) judges this
    carrier, not where the LO is, and the mode owner asks it again when the run starts. ``tx init`` is refused
    while a run is asked or goes on. The next receive start tunes to the receive frequency again. The network has no
    frequency of its own for a run (``setFrequency(TX)`` of the Soapy module is only noted): it is this one.
``tx tone <20|40> <seconds> [rf] [amp 1..40] [k 1..175] [fmt iq8|w32] [verify 0|1]``
    A tone of k cycles per 351 samples (default 18, 1026 kHz at 20 MS/s), amplitude amp of 511
    counts (default 4), sent as packets of 351 (w32) or 702 (iq8) samples by the injector through the
    txs path, both groups prepared, refilled one whole group behind the play position, flipped on
    the model clock. ``fmt`` is the payload (8+8 bit or ready words), ``verify 1`` reads the written
    window back against the tone. Without ``rf`` the transmit chain stays off. With ``rf`` the
    library's loop transmit start turns the chain on, then CPU 1 restarts the index; allowed only when the
    carrier (the frequency and LO offset of ``tx init``) plus and minus the tone lies inside 2400 to
    2483.5 MHz with a 1 MHz guard at each edge. Returns at once; the summary prints when the run
    ends. The amp is the level: the S31's chain-on ignores the library's power step.
``tx kern [ref|fast|pie]``
    The expansion kernels: reference, plain C, PIE (CPU 1 vector unit). Each is checked against the
    reference and timed at the start of a run.
``tx inject [off|bench [iq8|w32]] [loss <permille>] [reorder <n>] [stall <ms>]``
    The injector's faults, also on the running stream: packets dropped (0 to 1000 permille), sent in
    reverse batches of n (up to 8), a pause of ms (0 to 50, in 10 ms slices) once a second. A stall beyond about 100 ms (64 zero
    passes at 20 MS/s) ends the run by design, as the flip scheduler's hang rule. ``bench``
    measures how fast it can make packets alone (not while a stream runs).
``tx cfg [lat <0|20..200>] [tol <0..1024>] [ovh <0..2000>]``
    The flip's ownership write latency in cycles (0: measured before each start, the default), the
    words a flip may land late before it counts, the cycles a step costs besides its words. Applies
    from the next start.
``tx stop [now]``
    Drain: one pass of zeros, then engine off and chain off. ``now``: at the next poll.
``tx hang [lock]``
    Test: the flip thread spins, the deadman (timer 1 interrupt on CPU 0, a tick per half pass,
    5 ticks without a flip) stops the engine and the chain goes off. With ``lock`` it spins with
    CPU 1's interrupts off (``arch_irq_lock()``, not with ``rf``): the abort of the thread may then never return, the report
    comes first and a new start is refused until a reset.
``tx stat``
    The statistics, and the stack bytes the flip and control threads never used.
``tx net``
    The network side: subscriber, run, kernel of the last run (a run from the network takes the PIE
    kernel when built, the fast one if PIE fails its golden check, ``tx kern`` overrides), the verify
    counts, the hook's counts by reason, control messages, statuses by part in cycles, the stacks.
``tx arm <minutes>``, ``tx disarm``
    A run from the network may ask for RF (``vrt_tx --rf``) only inside the arming, after ``tx init``,
    with the carrier inside the band for the whole sample rate. ``tx arm`` is refused without a
    subscriber and prints the subscriber's address, port and MAC it arms: the arming is for that
    subscriber only. A takeover (VRTT), a new subscriber, VRTX or the 5 s silence ends the run and
    disarms (``tx arm`` again). A run on air drains when it is disarmed or runs out. ``vrt_tx --rf``
    keeps its subscription when the board refuses RF (code 5), says it waits for ``tx arm`` on the
    board's UART with its own address, asks again every second and gives up (exit 4) after
    ``--arm-wait`` seconds (60).

First test without RF, on the board and then from the host (``tools/vrt_tx``)::

    tx boot ; tx init ; tx net
    vrt_tx --to <board address> --rate 20 --fmt iq8 --source board --verify --seconds 180

From GNU Radio or any SoapySDR app: the esdr module's ``vrt=<address>`` (``apps/osmosdr/soapy``) transmits to
this image with the same core as ``vrt_tx`` (device ``driver=esdr,vrt=<board address>``, RF off unless ``tx_rf=1``; the carrier is
still ``tx init <MHz>`` here, and ``tx arm <minutes>`` is typed when the module says it waits for it). See
``apps/osmosdr/README.rst``, "Transmit over Ethernet", and ``doc/dev/txs.md``, "Soapy".

Former app and renamed files
============================

This page was the README of the transmit-only app ``apps/txstream_eth``, which ``apps/vrt_49_2`` replaced on 2026-11-29.
What changed:

- The ``tx`` shell commands are unchanged: ``tx tone`` and ``tx init`` go through the mode owner (see `the mode owner <../../../doc/apps/vrt_49_2/internals.md#the-mode-owner>`__).
- The old ``src/tx_net.c`` is ``../src/net.c`` (shared with the receive mode).
- The old ``CONFIG_APP_TXS_INJECT`` is ``CONFIG_APP_VRT_TX_INJECT``.
- The old control thread ``tx_ctl`` is ``vrt_ctl``.
- The host tools are in ``../tools``.
- The measurements of the merged image are in the `measurements <../../../doc/apps/vrt_49_2/measurements.md>`__.

See also
========

- `App README <../README.rst>`__: build and variants; see also the `measurements <../../../doc/apps/vrt_49_2/measurements.md>`__.
- `Receive path <receive.rst>`__: the packets and the send path of the receive mode.
- `Host tool and tests <receive-tools.rst>`__: ``vrt_udp`` and the unit tests.
- `Shell on the UART <../../../doc/apps/vrt_49_2/shell.md>`__: the ``vrt`` commands beside ``tx``.
- `ESP32-S3 variant <s3.rst>`__: the XIAO ESP32S3 variant also streams VITA 49.2, over USB.

.. nav-start

Previous: `The receive path of apps/vrt_49_2 (former stream_eth) <receive.rst>`__ · Up: `vrt_49_2 reference <../../../doc/apps/vrt_49_2/index.md>`__ · Next: `The receive path of apps/vrt_49_2: host tool and tests <receive-tools.rst>`__

.. nav-end
