## Network protocol

The host feeds the board over UDP; the host tool is `apps/vrt_49_2/tools/vrt_tx.c`, the messages
are defined once in `apps/vrt_49_2/src/tx_proto.h` (plain C, big endian, `txp_*_put()` returns
the length or -1 for a buffer that is too small, `txp_*_get()` returns 0 or -1 for a wrong length or
magic; the values are checked by `txp_go_valid()`). The header is shared by the board, the tool,
the fake board (`tools/tx_fake.c`) and the test (`tests/host/vrt_49_2/test_tx.c`; `make -C tests/host/vrt_49_2
test`).

**Ports.** Control UDP 4992 on the stack, the cookie protocol of `apps/vrt_49_2/src/ctlproto.h`
(`VRTS`, `VRTC` + cookie, `VRTK`, `VRTB`, `VRTT`, `VRTX`) unchanged: renewal every 250 ms, 5 s
silence ends the session. Data UDP 4994, hook only, 1420 byte packets (16 header + 1404 payload:
702 iq8 samples or 351 w32 words), the format of `txs_wire.h`, stream ID = the session's. Data
and control come from **one** socket of the host (the hook accepts the subscriber's address and port).
Status goes from 4992 to the subscriber. IPv6 first, IPv4 too.

**Messages** (after the cookie handshake; `cookie` is the 8 bytes of VRTC; the host's messages are
honoured only from the subscriber and only with the right cookie):

| Message | Dir | Bytes | Layout (offset: field) |
|---|---|---|---|
| `TXGO` | host to board | 24 | 0: "TXGO", 4: cookie[8], 12: rate u8 (20 or 40 MS/s), 13: fmt u8 (0 iq8, 1 w32), 14: flags u16 (bit 0 RF asked, bit 1 verify CRC), 16: seconds u32 (cap, 0 none), 20: nonce u32 |
| `TXAK` | board to host | 28 | 0: "TXAK", 4: nonce u32 (of the TXGO or TXEN), 8: code u16, 10: flags u16 (bit 0 RF granted), 12: stream_id u32, 16: max_words u32 (per packet), 20: depth u32 (credit depth, words), 24: group u32 (window, 32768) |
| `TXEN` | host to board | 16 | 0: "TXEN", 4: cookie[8], 12: nonce u32. Drain and stop; answered by a TXAK (code 0, other fields 0), then TXST with the ENDED flag |
| `TXPG` | host to board | 24 | 0: "TXPG", 4: cookie[8], 12: seq u32, 16: t_ns u64 (the host's CLOCK_MONOTONIC) |
| `TXPO` | board to host | 24 | 0: "TXPO", 4: seq u32, 8: t_ns u64 (echoed), 16: b_ns u64 (the board's free running clock in ns when the ping was handled, any epoch) |
| `TXST` | board to host | 76 | 0: "TXST", 4: seq u32, 8: the 64 byte `txs_status_put()` record (session, play, contig, credit, restart, underruns, lost, late, stale; the layout is checked against the library by the test), 72: flags u32 (bit 0 RUNNING: play advances, bit 1 ENDED, bit 2 RF on) |

TXAK codes: 0 OK, 1 BUSY (a run goes on, or ended and not reset), 2 bad rate, 3 bad fmt, 4 bad
flags, 5 RF refused (not armed by `tx arm <minutes>` on the UART, or `txs_rf_ok()` says no), 6 not the
subscriber, 7 no resource, 8 unsupported (an image that does not transmit: `apps/vrt_49_2` on one core;
an older board answers 7). A TXGO retried with the same nonce while the run it started goes on is
answered with the same TXAK (the host resends every 300 ms until it gets one); after that run ended the
same nonce is a stale duplicate and gets code 7 (nothing starts). A silent host (no VRTS
renewal for 5 s) ends the run; no data for 200 ms during a run drains to zeros and stops (hang rule).
`session` of the status record is the stream ID.

**TXST** goes from a CPU0 thread or timer that reads the `txs_snap`, built once and reused, on
every flip and at least every 250 us while subscribed and a run exists (`play` is the first word
until RUNNING; `credit` before the first packet is the first window's end, then the end of the open
window + `depth`; `restart` as `txs_jit_restart()`). TXPO is answered at once from the same thread;
`b_ns` is any free running clock of the board (cycle counter or `k_uptime` in ns) read when the
ping is handled; only its differences matter (drift of a few tens of ppm is fine).

**Why the pings.** The host's play index estimate and its lead depend on the one way delays, which
are not equal in both directions and not constant (100 to 600 us on a busy network). TXPG/TXPO give
the least round trip (half of it is the base delay) and, with `b_ns`, the spread of the host to board
delay alone; the TXST records give the spread of the other direction.

**The sender (`vrt_tx`)**, pacing in `tools/tx_pace.h`, tested against a model board (`tx_board.h`):

- Estimate: `t0 = min over 100 ms of (arrival - play x ns_per_word) - owd_min`, play(t) = (t - t0)
  / ns_per_word. Error in the tests: 0 to 5 words at 20 MS/s, up to 80 at 40 MS/s with 20 ppm drift.
- **Credit limited, line rate capped** (not sample rate paced): the board writes the open window on
  arrival and the credit rises by G at each flip, so the sender sends everything up to the credit as
  soon as it knows it, in bursts of at most 4 packets back to back (`TX_BURST`, `src/tx_hold.h`; the pause after a burst makes up a late wakeup up to 30 us), each burst of n packets followed
  by a pause of n x (wire bits / `--max-mbps`, default 900) so that the average stays under the cap
  (a 1506 byte frame is 12.05 us at 1 Gb/s, 13.4 us charged at 900). A stream that does not fit the cap
  is refused (w32 at 40 MS/s is 1.3 Gb/s; iq8 at 40 MS/s about 660 Mb/s). The sender sleeps on a
  condition variable while it waits for credit and is woken by every TXST. The lead (words ahead of
  the estimated play index) is only a floor that warns (`lead_low`, `min_lead`, under G + 1000).
- What the network may be: after a flip the board needs the rest of the new window, G - depth words,
  by the next flip. So `D_status + D_data <= G/rate - ceil((G - depth)/packet) x line_ns - 300 words
  - one packet` (`txp_delay_budget_ns()`), plus the sender's own wakeup lateness at each of its 3
  or 4 wakeups a flip. From the simulation (constant one way delay both ways, bisection):

  | rate | depth | formula (status + data) | measured, exact sender | measured, up to 40 us late per wakeup |
  |---|---|---|---|---|
  | 20 MS/s | 7020 (before the PSRAM step) | 1115 us | 1138 us | 1033 us |
  | 20 MS/s | 13338 (now) | 1235 us | 1254 us | 1149 us |
  | 40 MS/s | 7020 (before the PSRAM step) | 303 us | 323 us | 206 us |
  | 40 MS/s | 13338 (now) | 424 us | 439 us | 334 us |

  vrt_tx warns when the delays it measures (least delay plus the measured spread of each direction)
  exceed the budget. The credit is never exceeded in any test (`over_credit 0`, board `far 0`).
- With the measured link (ping RTT 0.175 / 0.31 / 1.15 ms, modelled as 88 to 150 us one way and a
  575 us one way spike in both directions for 2 ms every 100 ms), 3 s: 20 MS/s depth 13338 had no
  underrun, depth 7020 29 (27 in steady state); 40 MS/s depth 13338 145, depth 7020 239. A 1.15 ms RTT
  spike now fits 20 MS/s; at 40 MS/s it needs a depth the board cannot hold (the budget at depth
  G is about 0.6 ms).
- Board side receive burst: the sender never puts more than 4 packets back to back (bursts follow each other a few us apart at the 900 Mb/s cap) on the wire (12.05
  us each, so the board's CPU1 at 8.6 us a packet keeps up: the model queue is 1 packet). Network
  jitter can merge two bursts into one run of 32 or more at the receiver, still at the line rate, so the
  queue stays at 1; only a stall of the board's CPU fills the 16 descriptor ring (a 5 ms stall puts
  the whole backlog, 57 packets at 20 MS/s, 133 at 40 MS/s, in the queue: the ring overflows and
  the credit rule cannot prevent it).
- A run that starts after a wait for the arming (`--rf`, TXGO refused with code 5 until `tx arm`) is the run of a
  start without it: the refusals and the pings leave nothing in the pacing (`test_wait()` in `tests/host/vrt_49_2/test_tx.c` checks
  the state; `loopback_test.sh` runs it against `tx_fake -R 3`). Two things of that wait were not: the control
  loop's once a second report was timed from the program's start, so after the wait it printed the wait's seconds
  at once (three lines of "sent 0 words": no stalled run, only lines) and, worse, woke the loop at once, every pass,
  for the whole wait (the loop spun at 100 % of a core, then went to sleeping on the sockets when the run started:
  a thread that has just used 3 s of CPU may wake late behind the other tasks of the host, and a status taken a
  millisecond or two late is what the first board run with a wait showed: status delays up to 1969 us against
  389 us in a run without it, more than depth 7020 carried, 53 resyncs and 52,499 words lost in the first half
  second; this is the most probable cause, found by reading the code and the log, not yet confirmed by a second
  run on the board). The loop now keeps its report time ahead of the clock until the run starts. And a resync at the
  edge of the credit (the usual place of a sender that is credit limited: room under a packet) jumped to
  `credit - packet`, below the sender's own index: the last packet's words were sent again (the board counted
  19,986 duplicates, 377 per resync on average); it waits for the next flip's credit instead (`txp_pace_plan()`,
  tested in `test_wait()`).
- Resync (a stall of the board or of the host): a packet that would arrive before play + (least delay +
  100 us) is late for any window, so the sender jumps to `max(restart of the board, that horizon)`,
  never beyond the credit, and continues; the gap is zeroed by the board. A 5 ms board stall costs 3
  underruns at 20 MS/s (7 at 40), a 50 ms host stall one per window played without data (31 at 20
  MS/s); none later than 20 ms after the end of either; the lead is back in the band 0.3 ms after the
  first status that follows. A delay spike (a stalled ping answer counts as one) raises the lead
  for the next second, capped at 1 ms of delay.
- Threads: the main thread is the control thread (poll, handshake, renewals, pings every 5 ms,
  statuses into the estimator under a mutex, a line a second); the sender thread plans, fills 6
  packets and sends them with one `sendmmsg` (or one GSO `sendmsg`, `--gso`), then sleeps (absolute
  `clock_nanosleep`) until `--spin-us` (30) before the wake time and spins the rest. `--rt` tries
  SCHED_FIFO 20. About 4800 wakeups a second at 20 MS/s, 9600 at 40, 200 pings and 4000 statuses a
  second on the control thread. The tone is a table lookup (a few ns a sample).
- Before TXGO the tool sends pings for 0.5 s (100 pongs) so that D_max is known when the run starts.
- Samples: `tone:kHz[:amp]` is a pure function of the stream index (phase continuous over any gap), <!-- term-ok -->
  `file:PATH` (raw iq8 pairs or w32 words, `--loop` repeats it, else zeros), `stdin` (a 16 MiB ring;
  after a resync it continues where it was, so it is delayed by the gap). Amplitude in iq8 counts
  (1 count = 4 DAC counts of 511; w32 tones use the same scale): default 1; above `--max-amp` (4) the
  tool refuses (exit 2) unless `--allow-amp`; files are scanned first; stdin needs `--allow-amp`.
  The board does not clip.
- Exit when the board ends the run: TXST with ENDED, or not RUNNING for 200 ms after it was, or no TXST for 2 s in
  the run: exit 1 at once ("the board ended the run").
- Exit codes: 0 clean (no underrun, lost or late word, no resync, no send error), 1 not clean or no
  contact, 2 usage or amplitude refused, 3 another host has the stream or the board is busy, 4 the
  board refused TXGO (RF, rate, flags).

**Tests.** `make -C tests/host/vrt_49_2 test`: `test_tx` (address and undefined behaviour
sanitizers: messages and bounds, status layout against `txs_status_put()`, header against
`txs_wire_parse()`, the tone, the sliding minimum, 14 simulations of the pacing at 20 and 40 MS/s)
and `loopback_test.sh` (vrt_tx against `tx_fake`, which parses the packets with the board's
`txs_wire_parse()` and checks every payload against the tone; nothing leaves the machine).

**Reusing the core.** `apps/vrt_49_2/tools/tx_core.h` (with `tx_pace.h`, `tx_proto.h`) is the whole
session, credit, pacing and header logic as plain C (static inline, no sockets, clocks, threads,
globals or printing; the caller passes CLOCK_MONOTONIC ns and serialises calls). `vrt_tx.c` is only the
CLI around it. The Soapy module (`VrtTx`, section "Soapy" below) uses it as: `txc_init()` for each session; a control
thread loops `txc_poll()` (send each datagram) and sleeps until `txc_wake()`; the link's receive thread passes every
datagram from port 4992 to `txc_rx()` and wakes the sender on `TXC_EV_STATUS`. `writeStream()` converts and pushes
samples into a ring (it blocks only while the ring is full); a sender thread plans with `txc_plan()` (bursts of
at most `TX_BURST` packets, credit limited) from what the ring holds, copies the samples after `txc_header()`,
sends with `sendmmsg` and sleeps to the plan's wake time. END_BURST (or a deactivation) marks the end: when the ring is
drained the sender calls `txc_stop()` (TXEN goes out from `txc_poll()`, `TXC_DONE` when the board reports ENDED, then
VRTX); `readStreamStatus()` maps the `txc_counts()` of all sessions (underruns, late, lost, resyncs) to
`SOAPY_SDR_UNDERFLOW`/`TIME_ERROR` events. A TXAK that allows no whole packet (`max_words` 0, or 1 for iq8) fails
the run with `TXC_FAIL_BADACK`.
