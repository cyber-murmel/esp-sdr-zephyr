# Transmit stream: the library

<!-- nav-start -->
Previous: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Up: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Next: [Transmit stream: board findings](txs-board-findings.md)
<!-- nav-end -->

Status: built; tested on native_sim (`tests/unit/txs`). This page belongs to [Transmit stream (lib/esp_sdr/src/txs)](txs.md); the other pages are [Transmit stream: board findings](txs-board-findings.md), [Transmit stream: network protocol and Soapy](txs-network.md) and [Transmit stream: the board side](txs-board-side.md).

## Headers

| Header | Contents |
|---|---|
| `txs_pos.h` | Position model: the 32 bit cycle counter to the 64 bit index of the word the DAC plays now. cpw 4, 8, 16, 24. Needs one read per 2^32 cycles. |
| `txs_flip.h` | Flip scheduler: two groups of 32768 words, the free window `[next, next + 32768)`, `txs_flip_poll()` returns FILL, ZERO, IDLE, FLIP or OFF; point of no return, late flip accounting, stop NOW and DRAIN, hang passes. |
| `txs_jit.h` | Jitter cursor: packets by absolute index into the free window, gap zeroing, holes refilled by reordered packets, duplicates, late, waiting, far; close at the point of no return (underrun); restart index. |
| `txs_credit.h` | Credit limit and the 64 byte status record. |
| `txs_wire.h` | VITA 49.2 signal data, TSI none, TSF sample count, 16 byte header; parser and header writer. |
| `txs_expand.h` | Kernel table (`ref`, `fast`, `pie`): 8+8 to DAC words, ready words, zero fill. |

## The CPU1 loop

Loop of the CPU1 thread, as the end to end test (`tests/unit/txs/src/test_sim.c`) drives it:

```
txs_flip_init(&f, &cfg, first)   returns -1 for a margin below lock_lead + chunk * zcost + overhead
loop:
  pos = txs_pos_update(&p, counter)
  op  = txs_flip_poll(&f, &p, j.cursor)
  FILL: take the first queued packet that is not waiting (idx, n); cw = min(n, chunk);
        end = txs_flip_fit(&f, &p, j.cursor, idx, idx + cw)   (a reordered packet filling a hole
        costs time and saves no zeroing: fit knows; end <= idx: nothing fits, poll again);
        txs_jit_packet(&j, idx, end - idx, &place); zero place.zero, expand place.put with the
        kernels. Whatever the verdict, `used` words are dealt with: advance the packet by used.
        A packet left with words (a tail past the window's end, also after LATE and DUP, or WAIT)
        waits for the next flip.
  ZERO: txs_jit_close(&j, f.mode == TXS_DRAIN, &span); zero span
  FLIP: lock, spin to txs_flip_aim(&f, &p) (the due time less write_lat), write the ownership
        (the DAC takes group_of(f.next)), unlock; then
        txs_pos_update(&p, counter); play = txs_pos_word_after(&p);
        txs_flip_done(&f, play, j.cursor, j.win_data);
        if f.dac_group is not the group written (a flip missed by groups), write f.dac_group;
        txs_jit_flip(&j, &f); let the waiting packets try again
  OFF:  engine and chain off
```

Rules the tests pin down:

- **Late and early flips.** A flip late by L words plays L words of the old content; the window is
  still the right one afterwards. A flip early by E words does the same for E words. All counted in
  `stale_words`. The spin to the due time ends 1 to 13 cycles late and the write takes 40 to 51
  cycles: aim at `due - write_lat` (`txs_flip_aim()`, write_lat the least the write takes). A flip
  counts as late (`late_flips`) only beyond `tol` words; within it, `slack_flips`. The model has
  no better knowledge than its own clock: where the engine's group switch lands within a word
  is not visible to the CPU.
- **Missed flips.** A flip missed by whole groups (a hung thread) plays groups * 32768 stale words:
  the old window's group is transmitted again, and so is the group of the window playing at `play`, which
  was never refilled. The window moves on by `groups`. The ownership to write is `f.dac_group`, the
  group of the window playing at `play`: not the group of the old `next` (they differ whenever
  `groups` is even). During DRAIN a missed flip ends in OFF (`TXS_STOP_MISSED`): the zero window
  was never played.
- **Point of no return.** `rest * zcost + margin` cycles before the flip. At it the rest of the
  window is zeroed, so the timeline never shifts. A write [lo, n) is allowed by
  `txs_flip_may_write()` (the largest by `txs_flip_fit()`) when the time to the due time covers its
  words at `cost`, a gap before it at `zcost`, the zeroing of what remains and the margin. Words
  below the cursor (a hole filled by a reordered packet) cost the same and shorten nothing. An
  empty write, or one outside the window, is always fine, so a packet that only waits or is late
  never blocks the queue.
- **Margin rule.** `margin >= lock_lead + chunk * zcost + overhead`, `write_lat <= lock_lead`,
  `cost > zcost`; `txs_flip_init()` returns -1 otherwise.
- **Underruns.** A window closed short, or handed over short after data was seen, is an underrun
  (`txs_jit.underruns`): the sender resyncs on that count.
- **Credit.** The limit is `max(win_end, contig, play) + depth`, `win_end` the end of the open window
  (`txs_jit.hi`: the group being filled while the other plays). Words inside the open window are
  written the moment they arrive, so only what lies beyond its end waits in buffers, and the limit
  does not follow the fill: it rises by G at each flip. Before the first data word the limit is the
  window's end alone (the host fills the first window first); with no window published
  (`win_end` 0) it falls back to `contig + depth`. One rule: depth is the buffers' capacity in words
  of the session's smallest packet, less two packets (one split by a window's end, one in progress),
  `(TX_BUFFERS - 2) x max_words` = 13338 words (19 packets of 702; w32 6669; it was 7020 with the pool of 34
  buffers). The status goes at
  every flip and at least every 250 us. The queue peaks at depth / packet + 2 buffers because the
  fill is faster than the arrival (a sender capped at 900 Mb/s sends a packet in 13.4 us, the fill
  takes 8.6). `txs_jit_init()` takes `ahead` and `depth` and returns -1 unless `ahead >= depth`: a
  sender that keeps to its credit never starts a packet past `hi + depth`, so packets beyond
  `hi + ahead` are a rogue sender's and are dropped as FAR. Simulated (`test_round_trip`,
  `test_sim.c`): 300 and 600 us round trip, credit updates every 250 us and at each flip, 20 and 40
  MS/s: no loss, late word or underrun with 12 buffers except 600 us at 40 MS/s, which needs the
  depth `rate x (RTT + 120 us)` (45 buffers, not available).
- An 8+8 packet carries an even number of samples (the payload is whole 32 bit words).
- The payload of a frame sits at 2 mod 4 (Ethernet 14, IPv4 20 or IPv6 40, UDP 8, VITA 49.2 header 16); the
  kernels take 0 and 2 mod 4 and read nothing past the payload (tested under the address
  sanitizer, `unit.esp_sdr.txs.asan`).
- Words played after a late OFF (an engine switched off after the end of the DRAIN window) are not
  counted by the scheduler.

## Threading

The scheduler, the jitter cursor and the position model belong to the CPU1 thread; the position
model reads that core's cycle counter (`mcycle` is per core), so it is updated there and nowhere
else. For the other core (CPU0):

- A stop: `txs_flip_request(&f, TXS_STOP_DRAIN or TXS_STOP_NOW)` (one atomic word, NOW wins); the
  CPU1 thread takes it in `txs_flip_poll()`. Never call `txs_flip_stop()` from another core.
- The status: the CPU1 thread builds the record (`txs_status_make()` reads the live state and the
  play index) and publishes it with `txs_snap_write()`; CPU0 reads with `txs_snap_read()` (retry on
  false) and sends it. A 64 bit load is two loads on RV32: a plain read of the live state tears,
  the sequence lock does not. Counters for a shell command are read the same way.

## Placement

The hot functions carry `ESP_SDR_CODE(PACED_CHUNK, ...)` (scheduler, cursor) and
`ESP_SDR_CODE(PACED_SAMPLE, ...)` (kernels), the nearest existing categories. Everything of this
module that the CPU1 thread calls is PACED_CHUNK or PACED_SAMPLE now, the wire parser, the status
record, the snapshot, `txs_flip_aim()` and `txs_flip_stop()` too (they ran from flash in the first
board runs). What it calls outside the module: `net_buf_unref()` (the thread gives each
packet back) is Zephyr's, and with `apps/vrt_49_2/ram_netbuf.ld` it, `net_buf_destroy()`, the fixed
allocator's `fixed_data_unref()` and its const callback tables run from IRAM (230 B of group 0), not from flash.

## Cycle notes (RV32, no 64 bit hardware)

The first board run spent about 1700 cycles on a 128 word step besides the kernel. The hot path no
longer multiplies or shifts 64 bit values:

- `txs_pos_update()`: the remainder sum and the shift in 32 bits (one carry), the 64 bit add of the
  index only.
- `txs_pos_cycles_to()`: a 32 bit multiply when the distance is below 2^26 words, else the old
  64 bit one.
- `txs_flip_may_write()`: offsets from the window's start in 32 bit (products of at most 32768 words
  and 32767 cycles); the old 64 bit version stays as the path for a fill index outside the window
  or costs above 32767.
- `txs_flip_fit()`: one `may_write` test for the whole range, the binary search only when it does not <!-- term-ok -->
  fit (the usual case is one test instead of 7 to 10).
- `txs_flip_poll()`: a plain load of the request word, the atomic exchange only when set.

The unit tests (`tests/unit/txs`, native_sim/native/64, also under the address sanitizer) pin the
results to those of the 64 bit code. `tests/unit/txs/src/test_sim.c` also has the window dynamics of
the real configuration (`test_real_config_*`): a sender in step with the clock needs 3000 words
(150 us) beyond a group of lead, the credit depth is the stall it rides out (12 buffers of 702 words:
300 us, 19: 500 us, 34: 1100 us), and a status every 175 us (depth / rate / 2) costs the sender
nothing, one every 351 us blocks it on the credit hundreds of times as often. The placement of the
CPU1 thread (IRAM, no flash fetch in the window) is done by per-function rules in
`apps/vrt_49_2/place.h`, not by new categories. The kernel tables (const, read once per packet) stay in
flash.

<!-- nav-start -->
Previous: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Up: [Transmit stream library (lib/esp_sdr/src/txs)](txs.md) · Next: [Transmit stream: board findings](txs-board-findings.md)
<!-- nav-end -->
