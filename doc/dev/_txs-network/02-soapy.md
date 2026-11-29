## Soapy (the esdr module's transmit stream)

`apps/osmosdr/soapy/SoapyEsdr.cpp`, class `VrtTx` (inside the `VrtLink`): `driver=esdr,vrt=<address>` against a
A transmit-only board (the older transmit image) is a SoapySDR device with one TX channel (a receive-only board keeps its one RX channel); `apps/vrt_49_2` has both.
User documentation (device arguments, formats, the GNU Radio example, `SoapySDRUtil --probe`) is in
`apps/osmosdr/README.rst`, "Transmit over Ethernet"; this section is how it uses the core.

- **Detection.** Three images answer on port 4992 (the receive-only and the transmit-only image of older firmware, and the half duplex image `apps/vrt_49_2`), told
  apart by two answers, each a positive one (silence proves nothing: a board under its rate limit, or a lost datagram, is silent
  too): the VITA state query of the `VrtLink`'s opening (the transmit image takes no VITA command: three unanswered queries, 1.5 s), and the
  transmit side, `probeTx()`. That is a TXAK to a TXGO sent with the socket's cookie *before* subscribing: such a host is not the
  subscriber, so nothing starts and the board answers "not the subscriber" (code 6), idle or in another host's use (up to 0.4 s of
  tries, the cost a receive-only board has now). The probe's TXGO has `rate_msps = 0`: both boards check the subscriber first (`!sub`
  in `net.c` and `vrt_disp.c`), so a stranger gets code 6 whatever the values, and even the subscriber's would be refused with code 2
  (`txp_go_valid()`): nothing can start by a mistake of the probe. When only the transmit side answered, the query is asked again
  (up to 3 times, 0.1 s apart, 500 ms each) before the module takes it for the transmit-only image: the half duplex image answers it in every
  mode but at 2 a second from a source and 10 in all, so one lost or limited answer must not turn it into a transmit-only board
  (it would have no receive channel). The cost: a transmit-only board opens about 1.5 s later; or, only when the query was not answered, the old way: after the cookie handshake a
  TXPG answered with a TXPO (up to 0.5 s more, then VRTX). Query only is the receive-only image (`setupStream(TX)` throws "receives
  only"), the transmit side only is the transmit-only image (`txOnly()`: 0 RX and 1 TX channel), both is the half duplex image (`hdx()`:
  1 RX and 1 TX channel, hardware key "ESP-SDR vrt_49_2 (half duplex VITA 49.2 over UDP)", `getFullDuplex()` false). Neither is the
  "no answer" error. RX on the transmit image is refused with the reason (`activateStream` returns `SOAPY_SDR_STREAM_ERROR`).
- **Half duplex image in one device.** Receive and transmit stream share the `VrtLink`'s socket and subscription. The board stops
  receiving at the TXGO and goes back to it by itself when the run is over and the subscription is live, so the transmit stream
  **pauses** the receive stream of the same device (the decision of 2026-11-29: a flowgraph with a source and a sink works half
  duplex, nothing refuses and no error stops it):
  - **One decision lock.** GNU Radio starts source and sink in their own threads on the same cached device, so `startStreaming()`,
    `armStreaming()` (the `startStreamingL()` under it), `stopStreaming()` and `txBegin()` take `VrtLink::modeM_` (lock order:
    `modeM_` then `VrtTx::m_`; `rxm_` then `cfgm_`; the hooks `VrtTx` calls hold no lock of the link and use atomics only). Without it
    two interleavings were wrong: (A) RX subscribes and sends its settings, TX closes the gate, RX's acknowledges are dropped and its
    `dropSub(true)` sends VRTX, which kills TX's run; (B) RX sets `txGate_ = false` after TX's `txBegin()`: the gate is open during the run
    and `keepSub_` is false. The abort path (`txEnd()` after `VrtTx::stop()`, the TX abort) is free of `modeM_`: a deactivation never waits
    for an activation. `soapy_hdx -X n` activates both from two threads, in both orders with staggers in the receive start, n rounds.
  - `VrtLink::txBegin()` (from `startTx()`) closes a gate (`txGate_`, with `txUse_` while the transmit stream is activating or
    active, and `txLive_` while a session is live: `VrtTx` sets it in `newSession()`, clears it at DONE/FAILED, through `attachGate()`):
    `handle()` drops the board's data and context packets, the worker sends no settings (`applySetting()` only keeps the
    want: the board answers settings in a run "not executed"), and the 5 s silence is not a lost link, **while a run is live**: the
    check is `streaming_ && !gone_ && !txLive_ && now - max(lastRx_, txQuietNs_) > 5 s`, so after a failed run (the board
    rebooted) or in a pause between bursts the silence counts again, from the end of the run (`txQuietNs_`), and the link loss reaches
    the receive stream too (`vrt_link_up`). The TX/VRT* datagrams still reach `VrtTx::onDatagram()` and `onProto()` (the cookie).
  - The transmit session does not send VRTX at its end while the receive stream is active (`VrtTx::setKeepSub()`): it would end the
    receive stream too. The receive stream's renewals (`rxLoop`, 4 a second) keep the subscription; `stopStreaming()` does not send VRTX
    while the transmit stream is in use either. With no receive stream the session ends with VRTX as for the transmit-only image. A VRTX held
    back is **owed** (`vrtxOwed_`): `setKeepSub(false)` (from `stopStreaming()` and `stop()`) and the end of `stop()` send it once
    nothing needs the subscription any more, in either order of the two deactivations and in the window between the control thread's
    DONE and `txEnd()` of a concurrent shutdown: afterwards the board has no subscriber (`soapy_hdx -O 1|2`, then another client
    subscribes at once and is not told VRTB).
  - The gate opens at the first **data or context** packet of the board's receive mode (`gateOpens()`; not at a status, an acknowledge or
    any other datagram: the board answers a query in a run, too) with `txLive_` false. That is at `txEnd()` after the transmit stream's
    end, **and at the end of each burst** (`newSession()` closes it again, `txLive_` and `txGate_` true): while the transmit stream
    stays activated the board is receiving between two `END_BURST` bursts, and so is the module (`soapy_hdx -G n`). The stream
    resumes, with a rebase of the sample axis (`rebase_`: the reader's next block is `END_BURST`, whatever the length of the run),
    and the worker then sends what was set meanwhile (the ring restarts for it on the board: a gap, zero filled). On the resume, a
    setting that differs from the board's last good one holds the stream back (`holdUntilGood_`, cleared in `recomputeInForceR()`
    when want equals good) so that no samples at the old frequency or rate are delivered after `setFrequency()`/`setSampleRate()`
    returned. A packet with no samples (the board's first of a run, only the loss flag, the time of the ring's start) is not a
    position and is skipped.
  - `readStream()` has nothing to deliver in the pause: `SOAPY_SDR_TIMEOUT` (not `OVERFLOW` or an error: GNU Radio would print or stop),
    the log says so once. After the pause the samples are flagged `END_BURST` (the API's discontinuity flag; there are no time stamps
    to jump): a reader sees a gap, nothing in the data of the pause.
  - RX activated while TX is active: `armStreaming()` (the run holds the subscription and the board takes no settings): `streaming_`
    and the renewals are the receive stream's now, nothing is sent, the gate is closed and opens as above. `armedPending_` stays
    true until the first data or context packet; a VRTB while it is (the transmit activation failed busy, the board is another
    application's) sets `rxFail_ = -EBUSY` and `readStream()` returns `SOAPY_SDR_STREAM_ERROR` with the log line, instead of a timeout forever.
  - **Another application** (another socket: its VRTS gets VRTB, its TXGO TXAK code 6) is busy, in both directions, and pauses
    nothing: `activateStream()` returns `-EBUSY` (`EsdrBusy` in the module; not a SoapySDR code) and the log says "busy: another
    application has the board". TXAK code 8 ("this image does not transmit": a one core or injector build) is its own message.
- **Core.** `tx_core.h` is included as it is (the only change for C++ was `TX_STATIC_ASSERT` in `tx_hold.h`, which
  is `static_assert` in C++ and `_Static_assert` in C). While a stream is active the `VrtLink`'s receive thread passes every
  datagram of the control socket to `VrtTx::onDatagram()` (`txc_rx()`), which wakes the sender on each status. The
  control thread sends what `txc_poll()` wants. The data goes from the same connected socket with `sendmmsg` and an explicit
  address (port `vrt_dport`, 4994): Linux allows a destination on a connected UDP socket, and the board's hook wants
  the subscriber's address and port.
- **Sender.** As `vrt_tx`: `txc_plan()` (at most `TX_BURST` packets back to back, the line cap `tx_max_mbps`), packets taken from the
  ring, `txc_header()`, `sendmmsg`, `clock_nanosleep` to the plan's wake time less `tx_spin_us` (the thread's timer slack is 1 ns, not
  the 50 us default, which is as much as a burst's gap at 40 MS/s), the rest spun. Only whole packets are
  planned (the plan is committed when it is made), so when the ring has fewer than a plan the sender waits; if the board has less than
  half a window (`group / 2` = 16384 words) ahead of its play index and the ring is empty it plans two zero packets instead
  (counted as one UNDERFLOW event per episode, `starvedPk_` packets). Before the first packet it waits for a quarter of the ring (or 60
  ms), so that the credit's lead (about 46k words) is there when the board starts: the board stops a run that gets no data for 200 ms.
- **Samples.** `writeStream()` converts outside the lock into iq8 (or w32 words), saturates to `tx_max_amp` (4 by default; 4 DAC counts
  per iq8 count in w32) and counts the clipped samples; the board does not clip. CS16 is `>> 8` (iq8) or `>> 6` (w32), CF32 is `x 127`
  (`x 511`), CS8 as is (`x 4` in w32). Full scale in any format is therefore clipped unless `tx_allow_amp=1`.
- **Events.** `readStreamStatus()`: `SOAPY_SDR_UNDERFLOW` for the sender's starved episodes and the deltas of the TXST underruns
  (`txc_counts()`), `SOAPY_SDR_TIME_ERROR` for late + lost words + resyncs, 0 with `SOAPY_SDR_END_BURST` after ENDED of a drained burst.
  The counts of a session go into bases when the next session starts, and the END_BURST events are a counter (one for each burst
  the board ended, none for a session that failed): an event that was not read before the next burst's session started is still there.
- **End and restart.** `END_BURST` on a write marks the ring: when it is empty the sender calls `txc_stop()` (TXEN, answered by ENDED), the
  control thread sends VRTX and the session is over. The mark belongs to the session its samples are in: a write after `END_BURST` waits for
  that session to end and for the next one to be set up (`restart_`, `newSession()` on the control thread), and only then pushes its samples
  and sets its own mark, so that `newSession()` cannot clear the mark of a short burst written in one call. The new session is a fresh
  `txc_init()` and handshake (about a second: 100 pings before TXGO), and with RF the board is disarmed (VRTX) and wants `tx arm` again.
  `deactivateStream` drains the ring and waits up to `tx_ring_ms` + 6 s (plus `tx_arm_wait` with RF) for the end of a run, also when the last
  burst is queued for a session still being set up (it waits for that session to run); samples that are still not played then are logged
  ("queued and not played"). An activation that still waits for its run (the handshake, or `tx arm`) has nothing to drain: a
  `deactivateStream` from another thread abandons it at once (`activateStream` fails with "stopped while starting"), also when it comes
  before the activation has made the stream active (`requestAbort()`, looked at in `start()` under `lifeM_`). If the board never says
  ENDED after the TXEN retries, the core ends the session after 3 s on its own (`TXC_DONE`), and the burst counts as ended.
- **Threads and locks.** One mutex guards the session state and the ring. The writer converts outside it (into a buffer of its own
  that is never reallocated) and takes it only to push; the sender takes it to plan and to copy the packets out of the ring, and sends
  without it; the control thread queues what `txc_poll()` wants under it and sends without it (a send is a system call that can take the
  thread off the CPU while the sender waits for the lock). `quit_`, `active_`, `running_` and `abortReq_` are atomics. `running_` is "the stream runs": `start()` sets it
  under `lifeM_` unless a stop has begun, `stop()` clears it, and the device's `txRunning()` reads it (`txUsbRunning_` is the USB and
  serial links' flag). The sensors read the core under the lock; the session numbers come from a generator of the device, not a shared one. A TXAK that allows no whole
  packet (`max_words` 0, or 1 for iq8) is refused by `tx_core.h` (`TXC_FAIL_BADACK`): the pacing divides by the packet size.
- **Measured on the board** (2026-11-29, s31-cb1, the transmit-only image of this tree (now `apps/vrt_49_2`), RF off, the PC on a USB Ethernet adapter (r8152), ping RTT
  about 0.3 ms; logs in `build-clanker/host/s31c/board1/`). 20 MS/s: `vrt_tx` 30 s and Soapy CS8 20 s clean (0 underruns, lost, late).
  40 MS/s: `vrt_tx` 30 s: 30 underruns, 7 resyncs, 0 lost, 249,683 late words; Soapy CS8 20 s: UNDERFLOW 5, 2 resyncs, 39,474 late words;
  Soapy CF32 20 s: 9 underruns, 3 resyncs, 41,563 late words. So 40 MS/s is marginal on a desktop host for the module and for `vrt_tx` alike
  (the credit depth carries 0.33 ms), and the loopback test cannot show it (below). Soapy bursts: 5 short bursts, 5 acks, clean; `-Q -D`
  (deactivate right after the last write): all 200,000 samples played; 3 bursts with a partial tail packet: 3 acks, clean. To try for 40 MS/s:
  `tx_rt=1`, a wired NIC, the governor on `performance`, a quiet host (none measured yet).
- **Measured on the board, half duplex** (2026-11-29, s31-cb1 with `apps/vrt_49_2` (the default image), RF off, the same host and
  link; logs in `build-clanker/host/vrt492/board/`). `SoapySDRUtil --probe`: hardware `ESP-SDR vrt_49_2 ...`, `Channels: 1 Rx, 1 Tx`,
  TX range 2400 to 2483.5 MHz, rates 20 and 40 MS/s. `soapy_capture` RX 20 MS/s 10 s: 200,015,520 samples, 20.001 MS/s, 0 timeouts,
  0 END_BURST, 0 lost, 0 dropped by the board. `soapy_hdx` (one device, `-s 10 -t 10 -Q`): RX 10 s, then the transmit stream 10 s on the
  same device (199,999,800 samples, no underruns in the one run, 1 underrun and 1 resync in another: the usual 20 MS/s noise) with
  the receive stream delivering nothing (102 read timeouts of 100 ms, no error), RX resumed as soon as the transmit stream was
  deactivated (the first samples `END_BURST`, the setting made during the pause, 2442 MHz, then applied: one more gap, 22 ms, zero filled),
  RX 10 s again (200,004,160 samples, 0 timeouts); then the other order, TX first and RX activated while it is active
  (returned 0, nothing delivered meanwhile), the receive stream starting at the transmit stream's deactivation: 200,004,870 samples,
  0 gaps, 0 lost, 0 dropped by the board. Two applications: `soapy_capture` receiving 15 s (20.001 MS/s, 0 timeouts, 0 END_BURST,
  0 lost) while `soapy_tx` asked: `activateStream` -16 after 0.00 s, "busy: another application has the board"; `soapy_tx` transmitting
  12 s (239,999,760 samples, UNDERFLOW 0, TIME_ERROR 0, one END_BURST) while `soapy_capture` asked: -16, the same message.
- **Measured on the board, half duplex, review fixes** (2026-11-29, s31-cb1, `apps/vrt_49_2`, RF off, `build-clanker/host/vrt492/board3/`).
  Probe and detection as above (the rate 0 TXGO is answered code 6: `Channels: 1 Rx, 1 Tx`). `soapy_hdx -s 10 -t 10 -Q`: as before, TX
  activated after 0.52 s (the board's mode switch), RX paused with 102 read timeouts, resumed after 0.03 s with END_BURST, then the other
  order, 0 RX errors. `soapy_hdx -X 20` (both streams activated from two threads, both orders, a 2 MS burst, the resume checked): 20 rounds,
  0 bad; the transmit activation takes 0.51 to 0.58 s whichever stream is first, the receive stream 0.00 s (armed behind the transmit
  activation) or 0.05 s (first). `soapy_hdx -G 4` (the sink activated throughout, four 1 MS bursts, 0.9 s pauses): 4 resumes, all flagged
  END_BURST, about 17.96 M receive samples in each pause, ack 1 per burst, 0 bad. `-O 1` and `-O 2` (both streams, each order of the
  deactivations, then `soapy_capture` of another process 4 s later: 2 s at 20.001 MS/s, no VRTB). `soapy_capture` 10 s: 200,005,580
  samples, 20.000 MS/s, 0 timeouts. The two-application cases as above: `soapy_tx` while `soapy_capture` receives: -16 after 0.00 s;
  `soapy_capture` while `soapy_tx` transmits (239,999,760 samples, UNDERFLOW 0): -16. In the fake, `soapy_hdx -X 60`: 60 rounds, 0 bad.
- **Not done:** timestamps (`HAS_TIME` is ignored), a network retune (the carrier is `tx init <MHz>` on the UART; `setFrequency(TX)`
  only stores the value and logs once), a network gain (`setGain(TX)` is a logged no-op: the amplitude is the sample scale),
  rates other than 20 and 40 MS/s, 2 channels.
- **Tests.** `apps/osmosdr/soapy/tests/loopback_test.sh <vrt_sim> <soapy_capture> <module dir> <soapy_tx> <tx_fake>`: `soapy_tx.c` writes
  the board's own tone (`tx_tone_gen.h`) as CS8, CS16 and CF32 at 20 and 40 MS/s and with `tx_fmt=w32`; `tx_fake -B` compares each
  packet's payload with the tone from the word after the last one received (0 bad headers, 0 wrong payloads: the words of a packet and
  their order), and the packets among themselves by their stream index: the index against the words received (0 gaps, 0 dups: a lost or a
  repeated packet) and the tone's phase against the index (0 slips). The peak amplitude on the wire is checked (`peak`, the clip
  tests), and the nonzero words received against what `soapy_tx` wrote (a lost, repeated or dropped whole packet shows). Short bursts
  (4096 samples + END_BURST, 5 times, with and without waiting for each burst's end), a burst that ends in a padded packet (a sample
  count that is no multiple of the packet) and a deactivation during a restarted session are tests of their own, as are the RF wait
  (`tx_fake -R 3`, `tx_rf=1`), a deactivation while the activation waits for it (`soapy_tx -X`), a TXAK with no room for a packet
  (`tx_fake -M`), the clip counter, two bursts in one activation (`tx_fake -K`), the drain by deactivation, a receive-only board, RX on
  the transmit image and a dead board. The half duplex image (`vrt_sim -H`, the fake of `apps/vrt_49_2`: subscribe starts the receive
  stream, a TXGO of the subscriber stops it and runs the board model of `tx_board.h` with the payload checked as `tx_fake -B` does
  (`tx_check.h`), back to receiving at TXEN or VRTX; another host's VRTS is VRTB and its TXGO TXAK 6; state queries answered in every
  mode; `-O` answers TXAK 8) has its own cases: detection (`hdx-detect`, `hdx-held`, the three images' hardware keys), receive
  (`hdx-rx`), one device with both streams in both orders (`hdx-roundtrip` with `soapy_hdx`: pause with no samples, resume with
  END_BURST, a setting made in the pause arriving afterwards, the queued receive stream, 40 MS/s as `hdx-roundtrip-40`), a
  transmit stream longer than the 5 s silence rule (`hdx-long`), a second application busy in both directions (`hdx-busy-rx`,
  `hdx-busy-tx`: -16, the first one not disturbed), TXAK 8 (`hdx-onecore`), a simultaneous activation of both streams from two threads
  (`hdx-conc`: 12 rounds, both orders, no run killed, none busy), a burst flowgraph (`hdx-bursts`: the sink stays activated, four END_BURST
  bursts, the receive stream delivers in the gaps and is told END_BURST on each resume), the subscription let go of at the end in either
  order of the deactivations (`hdx-owed-1`, `hdx-owed-2`: a second client subscribes at once and is not told VRTB), both activated while the board is another
  application's (`hdx-conc-held`: every round ends -EBUSY, or the armed receive stream gets `STREAM_ERROR`), a slow mode switch (`hdx-slowgo`: `vrt_sim -W 1500`
  delays the TXAK by 1.5 s, as the board's switch can take, and the TXGO retries meanwhile are ignored) and a lost state query (`hdx-lostquery`: `vrt_sim -q 4`, the half
  duplex image is still the half duplex image). `vrt_sim -H` answers state queries as the board does, 2 a second from a source and 10
  in all (`-Q` turns the limit off, as for the receive-only cases). There are no retries: every run is one try. `MS40=info` in the environment
  makes the 40 MS/s cases (the receive case `clean40` and `tx-CS8-40`, `tx-CF32-40`; in `tools/loopback_test.sh`
  `iq8-40` and `w32-40`) report their failed checks as "info" and never fail the suite: CI sets it (a shared runner
  stalls a thread for milliseconds now and then, and a case fails about one run in 30 even on a quiet laptop),
  a local run does not.
  **40 MS/s on a loopback.** A window is 0.82 ms there and the real board's credit depth 0.33 ms (`TX_DEPTH_PKTS` packets), so a
  thread of the host that is stalled for a few hundred us is an underrun of the model board (measured: the board's statuses reach the
  receive thread up to 1 ms apart, wakes from `clock_nanosleep` come 100 to 200 us late, a `sendmmsg` of 4 packets to the loopback takes
  up to 200 us). `vrt_tx` itself, against `tx_fake` with the real depth, underruns in more than half of its 3 s runs on a laptop (8 of
  15 and 11 of 15 runs); the module with the same settings did in a quarter to a half of them before its control thread sent outside the
  lock and the sender's timer slack was set to 1 ns (then 0 of 20 with CS8 and 2 of 20 with CF32). The 40 MS/s runs of the test
  therefore give the model board a depth of 100 packets (`tx_fake -H 100`: 1.75 ms, the TXAK tells the sender) and the loopback no wire
  (`tx_max_mbps=3000`: the sender catches up after a late wake at line speed): they test the module's conversion, ring and sender at
  40 MS/s, not the margin of the real board, which is measured on the board. Of 30 single runs of the two 40 MS/s cases one failed,
  and its fake reported its own stall of 3.7 ms: a host that stalls a thread for milliseconds still fails a run.
  A check that fails anyway prints the fake's log: its last line says how often the fake itself was stalled (`own stalls over 300 us`, and
  the longest), and a stall of milliseconds there is the host (the fake is one busy thread on the same machine), not the module.
  The build matters: module and tools in one shell with one libc (`nix-shell -p soapysdr cmake gcc libusb1 gnumake`, not the
  Zephyr shell), the module optimised (SoapySDR's cmake default).
