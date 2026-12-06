# vrt_49_2 measurements

<!-- nav-start -->
Previous: [vrt_49_2 internals](internals.md) · Up: [vrt_49_2 reference](index.md) · Next: [osmosdr](../../../apps/osmosdr/README.rst)
<!-- nav-end -->

The dated bench runs and size numbers of the [vrt_49_2](../../../apps/vrt_49_2/README.rst) app, with the setup of each. Read it to see the evidence behind the README's results and what was and was not tested. Grades follow the [result grades](../../dev/writing.md#result-grades).

## Summary

| Quantity | Value | Grade | Entry |
|---|---|---|---|
| Receive 20 MS/s, 30 s | 845,686 packets, 0 lost, 0 dropped | M | [Receive alone](#receive-alone) |
| Receive 40 MS/s, 30 s | 1,692,376 packets, 0 lost | M | [Receive alone](#receive-alone) |
| Transmit 20 MS/s, 20 s runs | 3 of 5 clean, 2 with 2 underruns | M | [Transmit](#transmit) |
| Switch, `TXGO` to engine playing | 4.6 to 5.7 ms | M | [Switch times](#switch-times) |
| Switch, end of run to receive back | 16 to 23 ms to the radio retuned, once 160 ms | M | [Switch times](#switch-times) |
| One socket cycle, stream back | 346 to 377 ms after `TXGO` | M | [One socket](#one-socket) |
| Transmit run with `--rf` | not measured | not measured | [Not measured yet](#not-measured-yet) |
| Group 0, with MCUboot | 120188 of 131072 B | M | [Group sizes](#group-sizes) |

## Setup of the first round, 2026-11-29

Board s31-cb1, RF off throughout (no `--rf`, no `tx arm`), host on the same link (IPv6 link-local). One boot with the default image, the console captured, `vrt status`, `vrt mode` and `vrt check` before, in and after.

### Receive alone

30 s with `vrt_udp`:

- 20 MS/s: 845,686 packets, 600,437,060 samples, 0 lost on the network, 0 dropped by the board.
- 40 MS/s: 1,692,376 packets, 1,201,586,960 samples, 0 lost. One packet was flagged by the board (the first of a run, 0 samples), as the receive-only image had it.
- Descriptor waits 0, MAC underflows 0 with 16 transmit descriptors.

### Transmit

`vrt_tx --source board --fmt iq8 --rate 20 --seconds 20 --verify`, five runs, each followed by a 10 s receive run of `vrt_udp` (20 MS/s, 0 lost in all five).

- Three runs were clean. Two had 2 underruns, 702 words late and 1 resync (one packet, mid-run at 11 s and 19 s, not at a switch).
- The bank read back 0 wrong words in every run (11 runs in the boot).
- A control of eight `vrt_tx` runs back to back on the same image: 8 clean.
- An occasional mid-run underrun is also in the phase 0 numbers of the plain transmit-only image (2 of 8 runs unclean).

### One socket

`tools/hdx_cycle.py`, five cycles: subscribe, receive, `TXGO` without samples, ended by `TXEN` or by 150 ms without packets, the stream back on the same subscription.

- Every cycle clean, 0 data packets while the run goes on.
- The stream came back 346 to 377 ms after the `TXGO` (the run is about 330 ms).
- About 85,000 packets of each 3 s receive after it, without a jump of the packet count.
- Twelve cycles in an earlier boot likewise.

### Two sockets

- `vrt_udp` receiving 20 s (0 lost) while `vrt_tx` asked: "another host has the stream or the board is busy" (exit 3).
- `vrt_tx` running 15 s (clean) while `vrt_udp` asked: `VRTB`, "another host has the stream" (exit 3).

### Switch times

Board stamps (`vrt mode`, the log's "tx up" and "rx up" lines):

- `TXGO` to the receive mode quiet: 1.8 to 1.9 ms with the ring running (0.05 ms when it was not).
- `TXGO` to the engine playing: 4.6 to 5.7 ms. To the first whole-group flip: 6.3 to 7.4 ms.
- End of a run to the receive mode back: canary fill 0.44 ms, the two threads 0.13 ms.
- The ring enabled and the radio retuned (`have.valid` is cleared at each receive start): 16 to 23 ms, once 160 ms (the library's retune).
- The first ring node came 2.2 ms after that, and the first frame 0.3 ms after the first node.
- The diag16 phase search wanted a retry ("no clean sampling phase", then 0.9 s to the first node) once in about 70 receive starts.

### Canaries and checks

- 63 canary checks (the foot of group 3, group 1 above the receive data after each stop) in the boot, 0 words changed.
- `vrt check` 0, `tx boot` PASS (it needs the stream idle). `tcm_groups.py --hdx` PASS.

### One core and the injector

- One core (`onecore.conf`): receive 20 MS/s for 10 s clean. A `TXGO` is answered with code 8, `vrt_tx` prints "the board refused TXGO (code 8)", and the log says "this image does not transmit".
- The injector build: `tx tone 20 3 verify 1` through the mode owner starts and ends. The receive mode comes back at the next subscription, 0 words changed.
- The injector itself makes 9 to 12 Mwords/s, so it runs at 20 MS/s with underruns. The old injector build was not compared.

## After the review fixes

The review fixes were the query-state answer in every mode, the strict drain and the owner's recovery. One more boot, RF off:

- Receive alone, 30 s: 847,660 packets at 20 MS/s and 1,691,461 packets at 40 MS/s, 0 lost.
- Two `vrt_tx` runs of 20 s with a 10 s receive run after each: receive 0 lost, the transmit runs clean and with one late burst mid-run.
- `hdx_cycle.py`, five cycles CLEAN (0 lost, the stream back 347 to 377 ms after the `TXGO`).
- The two-socket cases were busy both ways again.
- The Soapy module's open probe (`SoapySDRUtil --probe="driver=esdr,vrt=..."`, query-state alone, three attempts of 500 ms) was answered by the idle board, by one that another host receives from, and by one in another host's transmit run. The log said "esdr: vrt using IPv6", 4 state answers, 0 beyond the budget.
- 43 canary checks and `vrt check` 0 words changed, `tx boot` PASS.
- One core: `vrt_tx` with and without `--rf` is refused at once with code 8 ("the board refused TXGO (code 8)", no waiting for an arming).

## Not measured yet

No transmit run with `--rf` was made with this image (RF is off in every test). So the radio chain after an RF run and the retune of the next receive start are by reading only.

## Group sizes

From `scripts/tcm_groups.py --hdx`.

| Image | Group 0 | Group 1 | Group 2 | Group 3 | Other |
|---|---|---|---|---|---|
| Default, without MCUboot | 124,028 of 131,072 B (libc arena 7,040 B) | 76,352 B | 131,072 B | 109,872 B (guard 64 B at its foot) | PSRAM 1,119,504 B (stacks and the 1 MiB heap region), LP RAM 548 B |
| Default, with MCUboot | 120,188 B (arena 10,880 B) | 76,352 B | 131,072 B | 109,872 B | as above |
| onecore, without MCUboot | 95,100 B | 61,888 B | | 95,040 B | |

Earlier numbers (undated, in the old README after the review-fix runs): group 0 122,868 of 131,072 B (arena 8,192 B), group 1 61,952 B, group 2 131,072 B, group 3 109,408 B (guard 64 B at the foot, free tail 1,104 B), PSRAM 16,256 B of stacks plus the heap region, LP RAM 548 B. The injector arena was 7,936 B. For onecore, group 0 was 94,844 B and group 3 94,944 B.

## Reset through MCUboot, 2026-12-01

Board-verified: `kernel reboot cold` runs MCUboot again. The mechanism is in the [internals](internals.md#mcuboot-and-the-reset-path); the test is "Reset through MCUboot" in [Regression tests](../../dev/testing-regression.md).

## Further reading

- **Use it:** [vrt_49_2 README](../../../apps/vrt_49_2/README.rst): what the app does and its headline results.
- **Go deeper:** [vrt_49_2 internals](internals.md): the mode owner and the reset path.
- **Go deeper:** [Receive at 80 MS/s](receive-80.md): the 4+4 bit mode.
- **Evidence:** [Regression tests](../../dev/testing-regression.md): the hardware cases that repeat these runs.

<!-- nav-start -->
Previous: [vrt_49_2 internals](internals.md) · Up: [vrt_49_2 reference](index.md) · Next: [osmosdr](../../../apps/osmosdr/README.rst)
<!-- nav-end -->
