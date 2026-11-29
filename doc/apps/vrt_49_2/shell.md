# Shell on the UART

<!-- nav-start -->
Previous: [Receive at 80 MS/s, 4+4 bit items](receive-80.md) · Up: [vrt_49_2 reference](index.md) · Next: [chancap](../../../apps/chancap/README.rst)
<!-- nav-end -->

Part of the reference of [vrt_49_2](../../../apps/vrt_49_2/README.rst); the 80 MS/s mode (the policy the `vrt lsb` command refers to) is on [Receive at 80 MS/s, 4+4 bit items](receive-80.md).

- `vrt status`: The mode, the subscriber, the stream's counters, the control path's, and the ring's starts: the items (8+8 bit, or
  at 80 MS/s 4+4 bit with the GPIO synchroniser's edge the start found clean and the window of 4 of the 10 bits,
  `lsb`, which stays out of the VITA 49.2 fields), the starts tried, refused and given up since boot, the refusals in a
  row, and at 80 MS/s the check of the run against the engine (`verified YES`, `NO` with the wrong samples of the best
  match, `SKIPPED`, and `vrt_vfy`'s totals; the library's own `verified` flag is 0 in this layout, it makes no
  check at the start). At 80 MS/s the library's start looks for the clean edge and on about 6 of 90 boots refuses at first
  (`-EIO`): the radio thread tries again `CONFIG_APP_VRT_RX80_TRIES` times, `CONFIG_APP_VRT_RX80_RETRY_MS`
  apart, then gives up until a setting, the subscriber or the mode changes, and the sender says so to the subscriber
  with a context packet whose Valid Data indicator is enabled and clear (`vrt_cmd_context_failed()`), once and then
  with the periodic context.
- `vrt mode`: The mode machine (starts, stops, runs, failures), the ownership register, the canary checks, the switch times of
  the last receive start and transmit run, the receive path.
- `vrt check`: The canaries now: the guard at group 3's foot, and in the receive mode the range of group 1 above the
  receive data.
- `vrt edge 0|1|2`: Diagnosis only: at 80 MS/s the starts take the GPIO synchroniser's falling (1) or rising (2) edge without testing
  it (0 looks for the clean one again, the default). A wrong edge spoils the samples (some lines take the next
  sample's bits); it is for seeing what that does to a stream. A ring at 80 MS/s starts again at once. The check of the run
  ends a start on an edge it finds wrong (the samples never go out) and drops the forced edge: the starts look for the
  clean one again, so this shows the check at work more than the stream of a wrong edge.
- `vrt level 0|1`: Diagnosis only: at every 80 MS/s start log what the first node of the run looks like in the window the library
  chose (`lsb`): the mean (the DC) and the spread of the I/Q nibbles in the window's steps, and the share at its
  ends. The window is chosen from a snapshot of the engine before the ring starts; the app reads the run's own
  first node instead of taking a second snapshot (the check's thread could, but the MAC would have to be held for it too).
- `vrt lsb auto|2..6`: The window of the 80 MS/s items: pinned to bits `[N+3:N]` of the receiver's 10 bits at the next start (a ring at 80 MS/s starts
  again at once), or `auto`, the policy above (fixed 5 with the automatic gain, the level's estimate plus one with a
  fixed gain).
- `vrt rx start|stop`: The receive mode may exist (it runs while a subscriber is there); stop ends it now. The subscriber stays, a
  transmit run is still possible.
- `vrt refuse N`: A test: the next N starts of the ring at 80 MS/s are refused as the library refuses them, without trying (N
  below the retry count shows the retries, N at or above it the give-up and its context packet).
- `vrt mtu [bytes]`: The IP packet size of the receive stream (default 1492, `CONFIG_APP_VRT_MTU_CAP`).
- `tx ...`: The transmit mode's commands (`tx boot`, `tx init`, `tx net`, `tx arm`, `tx stat`, `tx stop`,
  `tx tone` in the injector build, ...) as in [doc/transmit.rst](../../../apps/vrt_49_2/doc/transmit.rst). `tx tone` goes through the
  mode owner too. `tx init` holds the owner off while it runs and is refused unless the board is idle (it
  retunes the radio).

Not carried over from the receive-only image: the CPU load measurement (`stream status`'s "CPU free", two
spinning threads: group 3 has no room for their stacks and they would starve the idle thread the receive interrupt
rides on) and `stream bench`.

<!-- nav-start -->
Previous: [Receive at 80 MS/s, 4+4 bit items](receive-80.md) · Up: [vrt_49_2 reference](index.md) · Next: [chancap](../../../apps/chancap/README.rst)
<!-- nav-end -->
