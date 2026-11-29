# Transmit over Ethernet

<!-- nav-start -->
Previous: [Over Ethernet: the ESP32-S31 and the half duplex board](ethernet-receive.md) · Up: [osmosdr reference](index.md) · Next: [Protocol](protocol.md)
<!-- nav-end -->

Part of the reference of [osmosdr](../../../apps/osmosdr/README.rst); the other pages are [Over Ethernet: the ESP32-S31 and the half duplex board](ethernet-receive.md), [Protocol](protocol.md).

## Transmit over Ethernet: a transmit-only board

The same `vrt=<address>` reaches the S31's DAC stream (`doc/dev/txs.md`, "Network protocol") of a transmit-only
image (older firmware: `vrt_49_2` is the image that transmits now, [on the receive page](ethernet-receive.md#half-duplex-over-ethernet-the-vrt_49_2-board)), which only transmits: its UDP port 4992 answers the cookie
handshake (`VRTS`/`VRTC`) but no VITA command, so opening it logs "transmit image" after 1.5 to 2.0 s
(three unanswered state queries, then a TXGO sent before subscribing, which any transmit image answers with a TXAK
"not the subscriber", or a TXPG after the cookie handshake, answered with a TXPO) and the device has **1 TX channel and 0 RX channels**
(a receive-only board has 1 RX and 0 TX; opening that one takes about 0.4 s longer than before, for the TXGOs nobody answers). The TX stream is driven by the core of the command line sender
`vrt_tx` (`vrt_49_2/tools/tx_core.h`, the same code): credit limited bursts paced by the board's own
status records, a sender thread fed from a ring.

```console
SoapySDRUtil --probe="driver=esdr,vrt=fe80::1234%eth0"
```

```text
----------------------------------------------------
-- Device identification
----------------------------------------------------
  driver=esdr
  hardware=ESP-SDR transmit-only (DAC stream over UDP)
  serial=vrt:127.0.0.1:24777

----------------------------------------------------
-- Peripheral summary
----------------------------------------------------
  Channels: 0 Rx, 1 Tx
  Timestamps: NO
  Sensors: vrt_tx_packets, vrt_tx_underruns, vrt_tx_lost_words, vrt_tx_late_words, vrt_tx_resyncs, vrt_tx_clipped
     * vrt_tx_packets (VRT link: tx_packets): 0
     * vrt_tx_underruns (VRT link: tx_underruns): 0
     * vrt_tx_lost_words (VRT link: tx_lost_words): 0
     * vrt_tx_late_words (VRT link: tx_late_words): 0
     * vrt_tx_resyncs (VRT link: tx_resyncs): 0
     * vrt_tx_clipped (VRT link: tx_clipped): 0

----------------------------------------------------
-- TX Channel 0
----------------------------------------------------
  Full-duplex: NO
  Supports AGC: NO
  Stream formats: CS8, CS16, CF32
  Native format: CS8 [full-scale=127]
  Full gain range: [0, 0, 1] dB
    TX gain range: [0, 0, 1] dB
  Full freq range: [2400, 2483.5] MHz
  Sample rates: 20, 40 MSps
```

(The probe above is from a run against `tx_fake` on the loopback, `driver=esdr,vrt=127.0.0.1,vrt_port=...,vrt_dport=...`,
with SoapySDR from nixpkgs; the exact text depends on the SoapySDR version. The TX frequency range is where the board allows RF:
the carrier itself is set on the board.)

Device arguments (all optional, in the device string after `vrt=`):

| Argument | Default | Meaning |
| --- | --- | --- |
| `vrt_dport` | 4994 | the board's data port (`vrt_port` is the control port, 4992) |
| `tx_rf` | 0 | 1 asks for RF (TXGO flag): the board must be armed (below). Off by default so that test runs never transmit: the DAC runs and the chain stays off |
| `tx_arm_wait` | 60 | seconds to wait for `tx arm` on the board when RF is refused with code 5 |
| `tx_max_amp` | 4 | the largest `\|I\|` or `\|Q\|` in `iq8` counts (1 count = 4 DAC counts of +-511; `vrt_tx --max-amp`). The board does not clip, so the driver saturates every sample to this and counts the clipped ones (sensor `vrt_tx_clipped`, one warning in the log per stream) |
| `tx_allow_amp` | 0 | 1: no limit but the full scale (127, or 511 DAC counts with `tx_fmt=w32`) |
| `tx_fmt` | `iq8` | the wire format: `iq8` (8+8 bit, 702 samples a packet) or `w32` (ready 10+10 bit DAC words, 351 a packet; at 20 MS/s only, see `tx_max_mbps`) |
| `tx_max_mbps` | 900 | cap of the wire rate (the sender paces its bursts to it); a stream that does not fit is refused at activation (`w32` at 40 MS/s is 1.3 Gb/s; `iq8` at 40 MS/s 660 Mb/s). A loopback has no wire: raise it there |
| `tx_ring_ms` | 50 | the ring between `writeStream()` and the sender thread, in milliseconds of samples: this is the jitter of the application the stream absorbs, and the latency it adds |
| `tx_rt` | 0 | 1: the sender thread asks for SCHED_FIFO 20 (as `vrt_tx --rt`; needs the privilege, else it logs and goes on) |
| `tx_spin_us` | 30 | the sender's last microseconds before each wake time are spun, not slept |

Formats: **CS8** is native (iq8 as is, full scale 127). **CS16** is shifted right by 8 to iq8 (32767 is 127), or
by 6 to a 10 bit DAC word with `tx_fmt=w32`. **CF32** is scaled by 127 (by 511 with `w32`) and saturated;
1.0 is full scale. With the default `tx_max_amp=4` full scale is *clipped* to 4 counts: a CF32 or CS16
flowgraph should scale its output to about 4/127 (0.03) or set `tx_max_amp`/`tx_allow_amp` knowingly.
Only 20 and 40 MS/s exist (`setSampleRate` takes the nearest; `getSampleRateRange` lists both).

**20 MS/s is clean, 40 MS/s underruns now and then on a normal desktop host.** Measured against the real board
(a transmit-only image on the S31 CoreBoard, 2026-11-29, RF off, the PC on a USB Ethernet adapter, ping RTT about 0.3 ms):
at 20 MS/s `vrt_tx` (30 s) and this module (CS8, 20 s) had no underruns, lost or late words. At 40 MS/s
`vrt_tx` (30 s) had 30 underruns, 7 resyncs and 249,683 late words; this module (20 s) had UNDERFLOW 5, 2 resyncs and 39,474 late
words with CS8, and 9 underruns, 3 resyncs and 41,563 late words with CF32 (no lost words in any of them). The board's credit
carries 0.33 ms of delay at 40 MS/s (a window is 0.82 ms), and a desktop's scheduler uses that up now and then: the module's sender
is no worse than `vrt_tx` here. What may help, in this order (none of it measured on the board yet): `tx_rt=1` (SCHED_FIFO 20 for
the sender, as `vrt_tx --rt`; it needs the privilege, e.g. `ulimit -r` or CAP_SYS_NICE), a wired NIC instead of a USB adapter, the
CPU governor on `performance`, a quiet host. A larger `tx_spin_us` did not help in the loopback tests. The
UNDERFLOW and TIME_ERROR events and the `vrt_tx_*` sensors say what happened; the board plays zeros for what it did not get, so an
occasional underrun at 40 MS/s is a click or a gap in the signal, not a stop.

**Arming flow** (RF off first, with no antenna or a dummy load):

1. On the board's UART: `tx init <MHz>` (the carrier; default 2437). The module cannot retune over the
   network yet: `setFrequency(TX)` only stores the value and logs once that it must match the board.
2. Without `tx_rf=1` nothing is radiated: the DAC plays and the chain stays off.
3. With `tx_rf=1` the module sends TXGO with the RF flag. The board refuses it (code 5) until
   `tx arm <minutes>` is typed on its UART *after* the host has subscribed: the module keeps its
   subscription, logs once `` waiting for `tx arm <minutes>` on the board's UART (subscriber <address>) ``,
   asks again every second for `tx_arm_wait` seconds, and fails the activation if it was not armed.
   The arming belongs to the subscriber shown there (a new subscriber, a takeover, VRTX or 5 s of silence
   disarms; so does `END_BURST`: the next burst needs `tx arm` again).
4. `setGain(TX)` does nothing (logged once): the amplitude is the sample scale.

Other activation errors are explicit: busy (another host, or a run that ended and was not reset),
code 6 (not the subscriber), a board that answers the subscription but not TXGO ("does not run
the transmit side": a receive-only board does not know TXGO), no answer at all. The board has no receive
path in this image: `activateStream` of RX on the transmit image, or of one direction while the other is
active on one link, is refused with that reason.

Streaming behaviour: `writeStream()` blocks up to the timeout while the ring is full (the sender is paced to
the board's play position, so a producer is slowed to the sample rate) and returns `SOAPY_SDR_TIMEOUT` when
nothing fit. The sender starts when the ring holds a quarter of itself (or after 60 ms). If the application
falls behind and the board has less than half a window (16384 samples) of data ahead, the sender plays zeros
and the application gets `SOAPY_SDR_UNDERFLOW` from `readStreamStatus()`; the board's own underruns
count as UNDERFLOW too, late, lost words and resyncs as `SOAPY_SDR_TIME_ERROR`. `SOAPY_SDR_END_BURST`
in `writeStream()` drains the ring, sends TXEN and ends the session; `readStreamStatus()` returns 0 with
`SOAPY_SDR_END_BURST` when the board says it has ended, once for each burst (the events are kept until read, also when the
next burst has started). `deactivateStream` drains the ring the same way and waits up to `tx_ring_ms` + 6 s, plus
`tx_arm_wait` with RF, also for a burst still waiting for its session, and logs what it could not play; called from another
thread while `activateStream` still waits for the run (or for `tx arm`) it ends that wait at once. The next `writeStream()`
after an `END_BURST` waits for the old session to end and starts a new one (a new handshake, a second or so). Timestamps
(`SOAPY_SDR_HAS_TIME`) are ignored: the samples are played in the order written, as soon as the board has them. A run lasts at
most 3600 s (the board's limit); then `writeStream()` fails.

GNU Radio (osmosdr or soapy sink, same device string; `sample_rate` 20e6 or 40e6, a sink amplitude of 0.03 in
CF32 for 4 counts; the module's log says what it did):

```python
from gnuradio import gr, analog, blocks, osmosdr
tb = gr.top_block()
src = analog.sig_source_c(20e6, analog.GR_COS_WAVE, 1e6, 0.03)
snk = osmosdr.sink(args="numchan=1 soapy=0,driver=esdr,vrt=fe80::1234%eth0")
snk.set_sample_rate(20e6)
snk.set_center_freq(2437e6)   # only noted: set the carrier with `tx init 2437` on the board
tb.connect(src, snk)
tb.run()
```

With gr-soapy the sink block takes `driver=esdr,vrt=...` as its device argument and the same rate; the
stream format is CF32 (or CS8 for iq8 sources). Test without RF first: leave `tx_rf` off and read `tx net` on
the board (`apps/vrt_49_2/doc/transmit.rst`).

Tests (no board): `tests/loopback_test.sh` runs `tests/soapy_tx.c` against `vrt_49_2/tools/tx_fake`
on the loopback when given the two binaries; see the header of that script.

<!-- nav-start -->
Previous: [Over Ethernet: the ESP32-S31 and the half duplex board](ethernet-receive.md) · Up: [osmosdr reference](index.md) · Next: [Protocol](protocol.md)
<!-- nav-end -->
