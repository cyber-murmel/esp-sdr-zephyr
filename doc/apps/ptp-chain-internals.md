# PTP chain internals

<!-- nav-start -->
Previous: [PTP chain](../../tests/bench/ptp_chain/README.rst) · Up: [Apps](index.md) · Next: [ESP-SDR receive bench](../../tests/bench/rxbench/README.rst)
<!-- nav-end -->

How the [PTP chain](../../tests/bench/ptp_chain/README.rst) bench turns frames into clock offsets: the frame layout, the pairing of exchanges, the servo math, the PPS registers and the real-time rules. Read it to change the app or to judge what its numbers can and cannot say. The results are in the [PTP chain measurements](../dev/ptp-chain-measurements.md).

## Frame

EtherType 0x88B5, 60 bytes. The destination is the peer's MAC (`chain peer`); frames to us or to broadcast are accepted, others dropped. The source is the own MAC. After the 14 byte Ethernet header the fields are little endian (`src/chain.c`):

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | magic 0x7c1a <!-- hex-ok --> |
| 2 | 1 | version 1 |
| 3 | 1 | flags: bit0 reply, bit1 sender is seme, bit2 rx stamp valid, bit3 tx stamp valid |
| 4 | 4 | seq (each node numbers its own frames) |
| 8 | 4 | reply_to_seq (valid with the reply flag) |
| 12 | 2 | hops left (the receiver sends the next frame with hops-1 while hops > 0) |
| 14 | 2 | 0 |
| 16 | 12 | rx stamp: rx_seq, sec, subsec: the sender's rx stamp of the last frame it received |
| 28 | 12 | tx stamp: tx_seq, sec, subsec: the sender's tx stamp of its previous own frame |

## Chain and exchanges

The seme's timer sends the first frame of a burst with `2 * rounds - 1` hops. Every received chain frame triggers the next frame from the receive hook on both ends, until the hops run out. A lost frame ends that burst, and the next timer tick restarts the chain. The carried stamps flow across bursts, so no stamp is lost at a burst end.

An exchange is a pair of frames m (X to Y) and m+1 (Y to X), with m+1 a direct reply to m (reply flag and reply_to_seq). A pair spanning a burst gap would be biased by the rate offset times the gap. At node X, with t1 = X tx(m), t2 = Y rx(m), t3 = Y tx(m+1), t4 = X rx(m+1):

```
offset = ((t2 - t1) - (t4 - t3)) / 2      (Y minus X)
delay  = ((t2 - t1) + (t4 - t3)) / 2
```

Both pairings complete at each node, about one exchange per received frame:

- X started the pair: t2 comes in the reply and t3 in the next frame of Y. It completes one frame later.
- Y started the pair (Y tx p, X rx p, X tx s, Y rx s): it completes when the next frame of Y arrives. That frame is a reply to s or the first frame of the next burst, and it carries Y's tx of p and Y's rx of s.
- The carrier is matched by those carried sequence numbers only, so with one round per burst both nodes get one exchange per burst.
- It is stored as t1 = X tx s, t2 = Y rx s, t3 = Y tx p, t4 = X rx p. The same formulas then give Y minus X, so a log line is the same whichever side began.

The stats thread drops exchanges with a mean delay below 0 or above 100 us (`rejected`: stamps of two clock eras, for example after a peer reboot). After a servo step it also drops the exchanges whose t1 is from before the step. A burst tick is skipped (`skipped`) while a chain frame went in or out less than 1 ms ago. A servo offset of 1 ms or more sets the clock (`ptp_clock_set`); a smaller one adjusts it.

Lost frames, non-reply frames, repeats and reordered frames (u32 sequence compare with wrap) give no exchange. Stamps are int64 picoseconds from the start of the second of t1, with no rounding to ns.

## Servo

`chain servo on` runs a critically damped PI in the stats thread (`chain_servo` in `chain_math.c`): wn = TAU bw, kp = 2 wn, ki = wn^2, scaled for ps in and ppb out. Every period the mean offset of that period's exchanges drives it, and `ptp_clock_rate_adjust` gets the absolute ratio `1 + rate_ppb * 1e-9`. The driver scales its default addend, so the ratio is not cumulative; one addend step is 0.23 ppb.

The clock is stepped only when the offset is above the clamp, the first lock included. A step uses `ptp_clock_set` from 1 ms, else `ptp_clock_adjust`. It leaves the integrator and the learned rate alone, and the exchanges from before it are dropped. After more than 5 periods in a row that each stepped, the servo starts over from the nominal rate (`servo: ... restart`).

## PPS output

The registers are the ones of the DWMAC 3.7 PTP block at EMAC base + 0x700. The HAL's `emac_ptp_struct.h` places them as follows, checked with `offsetof` against the offsets in the driver's `eth_dwmac_priv.h`:

| Register | Offset |
|---|---|
| timestamp control | 0x700 |
| addend | 0x718 |
| target seconds | 0x71c |
| target nanoseconds | 0x720 |
| PPS control | 0x72c |
| PPS0 interval | 0x760 |
| PPS0 width | 0x764 |

The output goes to GPIO2 (J2 pin 7, `CONFIG_APP_CHAIN_PPS_PIN`) through the GPIO matrix (signal `EMAC_PTP_PPS_PAD_OUT_IDX`).

**Fixed mode** (`chain pps <n>`) writes the PPS0 control field, 0 to 15, with PPSEN0 off. Measured on the S31 (oscilloscope, digital rollover): 0 gives one pulse per second, one 13 ns increment wide. Mode n gives a rising edge every 2^(31 - n) ns of PTP time; mode 8 gives 8.389 ms, 119 edges/s. Every edge lands on the first increment past its nominal time, with a different increment phase, so many edges average far better than 1 PPS.

**Flexible mode** (`chain pps flex [width_us] [clk]`) sets PPSEN0 = 1 and TRGTMODSEL0 = 3 (target time starts the output, no interrupt). The interval and width registers get ticks - 1, the target is (second + 2, 0), and then PPSCMD0 = 2 starts the pulse train. A tick is the sub-second increment (SSIR, 13 ns with `FINE_SSINC`): 1 s is 76923077 ticks and a 1000 us width is 76923 ticks, so the period is 1.000000001 s in PTP time. `clk` counts in reference clock cycles (12.5 ns at 80 MHz) instead.

The S31's MAC has the fixed-mode PPS field only. `pps flex` selects flexible mode, writes a pattern to the interval register and fails with -19, because neither sticks. The measurement is in the [log](../dev/ptp-chain-measurements.md#flexible-pps-mode-on-the-s31-bench-2026-11-26).

## Reset and the MAC

The image has no software reset: it has no `CONFIG_REBOOT`, and a fatal error halts. A CPU reset does not reset the MAC, and the MAC's descriptors and buffers are in the TCM groups that MCUboot's second stage is loaded into. Without a software reset, nothing has to stop the MAC's DMA before one.

With `CONFIG_REBOOT=y` nothing else is needed. `CMakeLists.txt` includes `lib/app_common/reboot_s31.cmake`, which then wraps `sys_arch_reboot()`. The wrapper (`lib/app_common/src/reboot_s31.c`) stops the MAC.

The flash layout and MCUboot's trimmed configuration are `apps/multiapp`'s, and `boards/` includes the layout too: Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519. The image is signed with MCUboot's public development key (`root-ed25519.pem` in its tree) unless `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another. The release's `merged.bin` holds MCUboot and the image, to write at 0x0. The offsets are in the [flash layout](../dev/flash-layout.md).

## Real time

The EMAC interrupt, the hook, the burst timer and the stats thread are on CPU 0. The hook does no logging, allocation, blocking or `irq_lock`. The hook, the sender and the pairing are in IRAM (`place.h`, `chain_ram.ld`). Exchanges go through a lock-free single producer ring to the thread.

Counters (tx sent, slot busy, driver refused, tx stamp missing, rx stale or lost, ring overflow, re-entry) are in `chain info`. The stats thread reads the die temperature once a second through the ESP HAL, which locks interrupts on CPU 0 for a register read. The first read (range selection, a 300 us wait) is done when the thread starts, before a chain can run. A range change (outside -10 to 80 C) would wait 300 us again.

## See also

- [PTP chain README](../../tests/bench/ptp_chain/README.rst): build, shell commands and results.
- [PTP chain measurements](../dev/ptp-chain-measurements.md): the dated bench runs.

<!-- nav-start -->
Previous: [PTP chain](../../tests/bench/ptp_chain/README.rst) · Up: [Apps](index.md) · Next: [ESP-SDR receive bench](../../tests/bench/rxbench/README.rst)
<!-- nav-end -->
