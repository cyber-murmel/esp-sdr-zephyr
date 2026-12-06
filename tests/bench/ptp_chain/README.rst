.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_ptp_chain:

#########
PTP chain
#########

.. nav-start

Previous: `pcap internals <../../../doc/apps/pcap-internals.md>`__ · Up: `Apps <../../../doc/apps/index.md>`__ · Next: `PTP chain internals <../../../doc/apps/ptp-chain-internals.md>`__

.. nav-end

Two ESP32-S31-Function-CoreBoard-1 boards on a direct gigabit cable measure the offset between
their IEEE 1588 hardware clocks from MAC timestamps. Read it to build the bench, run the chain and
its servo, and see the results. You need two boards and a console on the UART of each.

Overview
********

The clock is the DWMAC's system time. The boards are cabled directly by gigabit Ethernet (PHY
YT8531). A self-sustaining ping-pong of raw Ethernet frames, the *chain*, runs between them.

Every number comes from MAC hardware timestamps, never from software time. The tx stamp is in the
transmit descriptor and the rx stamp in the receive descriptor.

- The MAC driver's receive hook answers each frame from the interrupt (``CONFIG_ETH_DWMAC_RX_FAST``).
- The transmit stamp comes back with the completion (``dwmac_tx_frame.stamp``,
  ``CONFIG_ETH_DWMAC_TX_FAST``).
- The board that starts the chain is the *initiator* (``seme`` in the code). The other board
  answers by itself and is the *responder* (``uke``). If both are started, the lower MAC stays
  initiator.

How the frames pair into exchanges, the frame layout and the PPS registers are in the
`PTP chain internals <../../../doc/apps/ptp-chain-internals.md>`__.

Hardware
********

- Two ESP32-S31-Function-CoreBoard-1 boards, cabled directly by gigabit Ethernet (PHY YT8531).
- The console is each board's UART (CP2102N).
- The PPS output is GPIO2 (J2 pin 7, ``CONFIG_APP_CHAIN_PPS_PIN``). Measuring it needs an
  oscilloscope on that pin of both boards.

Build and flash
***************

.. code-block:: console

   west build -p -b esp32s31_function_coreboard/esp32s31/hpcore --sysbuild tests/bench/ptp_chain

Flash both boards with ``west flash`` from the build directory.

- The image boots through MCUboot, built by sysbuild, and ``west flash`` writes both
  (`Flash layout <../../../doc/dev/flash-layout.md>`__,
  `Build and flash <../../../doc/apps/build-and-flash.md>`__).
- The image has no software reset: a fatal error halts. The
  `internals <../../../doc/apps/ptp-chain-internals.md>`__ say why and how to add one.

.. term-ok

The PTP subsecond mode is digital rollover (ns). ``CONFIG_PTP_CLOCK_DWC_MAC_FINE_SSINC=y`` gives
the 13 ns stamp grid at 80 MHz. ``chain_math.h`` converts binary rollover (2^-31 s) too.

Usage
*****

Run ``chain start`` on one board; that board is the initiator. It needs ``chain peer <mac>``
before ``chain start``. The shell commands:

``chain peer [aa:bb:cc:dd:ee:ff | clear]``
    The other board's MAC (``chain info`` prints a board's own). Without an argument it prints the
    peer.

    Frames go to the peer as unicast, never broadcast, so the boards can share a LAN. The responder
    learns the peer from the first valid chain frame and keeps it. Setting or clearing works only
    while the chain is stopped.

``chain start [interval_us] [rounds_per_burst]``
    Initiator: a burst every ``interval_us`` (default 7812, 128 bursts/s).
    Each burst has ``rounds_per_burst`` round trips of two frames each, default 1, at most 100.

``chain stop``
    Stop the bursts. The board still answers.

``chain stat on|off``
    Print the statistics every 1 s (see Output format).

``chain dump [n]``
    The last n (at most 4096) exchanges as ``seq,base_sec,t1_ps,t2_ps,t3_ps,t4_ps`` lines for host
    analysis. Servo steps appear as ``#`` lines.

``chain info``
    MAC, role, subsecond mode, PTP time, link state and speed, MAC rx counters, chain counters.
    The PTP clock's nominal rate is not readable from the app, because the driver sets it up.

``chain servo on [period_ms] [bw_hz] [clamp_ns]`` / ``chain servo off``
    On the responder: a rate-only PI loop in the stats thread (defaults 50 ms, 2 Hz, 500 ns).
    Default off. The stepping rules and the loop's math are in the
    `internals <../../../doc/apps/ptp-chain-internals.md#servo>`__.

    Every 1 s the responder prints ``servo n= mean= rms= rate= integ= steps=``: the mean and rms
    of the window's offsets in ps, and the applied rate and the integrator in ppb.

    With 1 round per burst the responder's exchange spans a whole burst interval and arrives a
    burst late. At the 2 Hz default that loop oscillated and locked out (see the log). Use at
    least 2 rounds per burst with the servo. The 0.085 ns run used ``chain start 10000 50``.

``chain pps <n>``
    Fixed mode, n from 0 to 15: the MAC's PPS output on GPIO2 gives a rising edge every
    2^(31 - n) ns of PTP time. Many edges average far better than 1 PPS.

``chain pps flex [width_us] [clk]`` and ``chain pps stop``
    Flexible mode: a pulse train with interval 1 s and width ``width_us`` (default 1000), started
    on the PTP second boundary two seconds after the command. ``clk`` counts in reference clock
    cycles (12.5 ns at 80 MHz) instead of ticks. ``chain pps stop`` stops the train. Absent on
    the S31, so use fixed mode (see Limitations).

``devmem`` is in the shell for register peeks.

Output format
*************

``chain stat on`` prints a line every 1 s. All offsets are peer minus local, in ps and ppb.

- ``n``: the exchanges of the interval.
- ``off``, ``rate``, ``rms``: a line fit of the offset over the fit interval. ``off`` is the value
  at its center, ``rate`` is in ppb and ``rms`` is the residual.
- ``delay``: the mean one-way delay.
- The counters, and the die temperature ``temp`` (``coretemp``, 1 degree C steps plus the fixed
  eFuse calibration offset; ``nan`` without the sensor). The servo lines carry ``temp`` too.

``chain info`` counts tx sent, slot busy, driver refused, tx stamp missing, rx stale or lost, ring
overflow and re-entry. The stats thread drops an exchange (``rejected``) when its mean delay is
below 0 or above 100 us. That means stamps of two clock eras, for example after a peer reboot. A
burst tick is skipped (``skipped``) while a chain frame went in or out less than 1 ms ago.

Results
*******

All values are in the `PTP chain measurements <../../../doc/dev/ptp-chain-measurements.md>`__,
with setups and dates. The chain runs are in-loop, with no external reference. The PPS runs use an
oscilloscope.

- On a direct gigabit cable: no frame lost in 3 million exchanges (M).
- 5.4 to 5.7 ns rms per exchange, mean one-way delay about 519 ns, TDEV 0.6 ns at 1 s at 128
  bursts/s (M).
- With the servo on: 0.085 ns rms of the 1 s offset means (M).
- PPS offset between the boards on a direct cable: -0.18 ns on average at mean delays of 516, 524
  and 532 ns (M).
  At mean delays of 520 and 528 ns it is -3.6 or +3.9 ns (M).
- Renegotiating the link until the delay is on an "even" level leaves about 0.2 ns (M; 6 link-ups
  each). The levels are specific to this cable and board pair; see the log.
- Over a cheap unmanaged gigabit switch: 2.3 ns rms of the PPS offset over link-ups (M).
- Unit tests on the host (``tests/unit/ptp_chain``) cover stamp conversion, pairing, signs and the
  fit.
- Fixed PPS mode 0 gives one pulse per second, one 13 ns increment wide (M). Mode 8 gives a rising
  edge every 8.389 ms, 119 edges/s (M).

Limitations
***********

- The offset is exact only for symmetric one-way delays. A cable and PHY asymmetry shows up as a
  constant bias of half the difference (0 or 4 ns per link-up on the direct cable).
- The stamp resolution is the 13 ns increment grid.
- The even or odd link-up rule of the direct cable does not carry over to the switch (correlation
  with the delay 0.5).
- ``chain pps flex`` is absent on the S31 (M, see the log): the PPS control register keeps only the
  fixed-mode field. ``chain pps flex`` and ``chain pps stop`` return -19, and a fixed-mode output
  runs on. Use fixed mode.

See also
********

- `PTP chain internals <../../../doc/apps/ptp-chain-internals.md>`__: frame, exchanges, servo and PPS registers.
- `PTP chain measurements <../../../doc/dev/ptp-chain-measurements.md>`__: the dated bench runs behind the results.
- `Bench tests <../../../doc/dev/testing-bench.md>`__: where this bench sits among the others.
- `Flash layout <../../../doc/dev/flash-layout.md>`__: the S31 partition table this image uses.
- `Build and flash <../../../doc/apps/build-and-flash.md>`__: shell conventions and recovery.

.. nav-start

Previous: `pcap internals <../../../doc/apps/pcap-internals.md>`__ · Up: `Apps <../../../doc/apps/index.md>`__ · Next: `PTP chain internals <../../../doc/apps/ptp-chain-internals.md>`__

.. nav-end
