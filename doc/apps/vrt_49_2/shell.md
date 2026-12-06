# Shell on the UART

<!-- nav-start -->
Previous: [Receive at 80 MS/s, 4+4 bit items](receive-80.md) · Up: [vrt_49_2 reference](index.md) · Next: [vrt_49_2 internals](internals.md)
<!-- nav-end -->

Every `vrt` command of the UART shell of vrt_49_2, with `tx ...` and the commands that were not carried over. Read it to
inspect the receive path or to diagnose an 80 MS/s start. The window policy behind `vrt lsb` is on
[Receive at 80 MS/s, 4+4 bit items](receive-80.md).

## Status and modes

- `vrt status`: the mode, the subscriber, the stream's counters, the control path's, and the ring's starts.
  - The items: 8+8 bit, or at 80 MS/s 4+4 bit with the GPIO synchroniser's edge the start found clean and the window of
    4 of the 10 bits (`lsb`, which stays out of the VITA 49.2 fields).
  - The starts tried, refused and given up since boot, and the refusals in a row.
  - At 80 MS/s the check of the run against the engine: `verified YES`, `NO` with the wrong samples of the best match, or
    `SKIPPED`, and `vrt_vfy`'s totals. The library's own `verified` flag is 0 in this layout, because it makes no check at
    the start.
  - At 80 MS/s the library's start looks for the clean edge and on about 6 of 90 boots refuses at first (`-EIO`). The
    radio thread tries again `CONFIG_APP_VRT_RX80_TRIES` times, `CONFIG_APP_VRT_RX80_RETRY_MS` apart. Then it gives up
    until a setting, the subscriber or the mode changes.
  - A give-up is told to the subscriber with a context packet whose Valid Data indicator is enabled and clear
    (`vrt_cmd_context_failed()`), once and then with the periodic context.
- `vrt mode`: the mode machine (starts, stops, runs, failures), the ownership register, the canary checks, the switch
  times of the last receive start and transmit run, the receive path.
- `vrt check`: the canaries now: the guard at group 3's foot, and in the receive mode the range of group 1 above the
  receive data.
- `vrt rx start|stop`: the receive mode may exist (it runs while a subscriber is there); stop ends it now. The
  subscriber stays, a transmit run is still possible.
- `vrt mtu [bytes]`: the IP packet size of the receive stream (default 1492, `CONFIG_APP_VRT_MTU_CAP`).

## The 80 MS/s window and tests

These commands (`vrt lsb`, `vrt edge`, `vrt level`, `vrt refuse`) exist only with `CONFIG_APP_VRT_RX80`, so not in the `onecore.conf` image.

- `vrt lsb auto|2..6`: the window of the 80 MS/s items.
  - A number pins bits `[N+3:N]` of the receiver's 10 bits at the next start; a ring at 80 MS/s starts again at once.
  - `auto` is the [window policy](receive-80.md#window-of-the-4-bits): fixed 5 with the automatic gain, the level's estimate plus one with a fixed gain.
- `vrt edge 0|1|2`: diagnosis only. At 80 MS/s the starts take the GPIO synchroniser's falling (1) or rising (2) edge
  without testing it. 0 looks for the clean one again, the default.
  - A wrong edge spoils the samples (some lines take the next sample's bits). The command is for seeing what that does to
    a stream. A ring at 80 MS/s starts again at once.
  - The check of the run ends a start on an edge it finds wrong (the samples never go out) and drops the forced edge. The
    starts look for the clean one again, so this shows the check at work more than the stream of a wrong edge.
- `vrt level 0|1`: diagnosis only. At every 80 MS/s start it logs what the first node of the run looks like in the window
  the library chose (`lsb`).
  - It logs the mean (the DC) and the spread of the I/Q nibbles in the window's steps, and the share at its ends.
  - The window is chosen from a snapshot of the engine before the ring starts. The app reads the run's own first node
    instead of taking a second snapshot (the check's thread could, but the MAC would have to be held for it too).
- `vrt refuse N`: a test. The next N starts of the ring at 80 MS/s are refused as the library refuses them, without
  trying. N below the retry count shows the retries, N at or above it the give-up and its context packet.

## Transmit commands

- `tx ...`: the transmit mode's commands, not in the onecore image (`tx boot`, `tx init`, `tx net`, `tx arm`, `tx stat`, `tx stop`, `tx tone` in
  the injector build, ...), as in [Transmit path](../../../apps/vrt_49_2/doc/transmit.rst).
  - `tx tone` goes through the mode owner too.
  - `tx init` holds the owner off while it runs and is refused unless the board is idle (it retunes the radio).

## Not carried over

From the receive-only image: the CPU load measurement (`stream status`'s "CPU free", two spinning threads) and
`stream bench`. Group 3 has no room for the stacks of the spinning threads, and they would starve the idle thread the
receive interrupt rides on.

## See also

- [App README](../../../apps/vrt_49_2/README.rst): the build, the images and the modes.
- [Receive at 80 MS/s, 4+4 bit items](receive-80.md): the window policy and the start checks.
- [Receive path](../../../apps/vrt_49_2/doc/receive.rst): packets and the send path.
- [Transmit path](../../../apps/vrt_49_2/doc/transmit.rst): every `tx` command.

<!-- nav-start -->
Previous: [Receive at 80 MS/s, 4+4 bit items](receive-80.md) · Up: [vrt_49_2 reference](index.md) · Next: [vrt_49_2 internals](internals.md)
<!-- nav-end -->
