## Goal and scope

### In scope

- Bursts in the 2.4 GHz band as the badge receives them.
- Best-effort demodulation and decoding on the P4.
- pcapng written by the image.
- A Wireshark extcap that only copies the stream and sets the badge up.
- A Lua dissector for the burst record.

### Out of scope

- Hopping beyond the survey's span (80 MHz, or 40 at 40 MS/s).
- Following connections across hops.
- LE Coded.
- Bluetooth BR/EDR decoding: its bursts come as burst records.
- Transmit.

## The P4 pipeline

The P4 has two cores at 360 MHz. The pipeline's threads and their CPUs:

```
C6 --SDIO--> sdio_reader (2, CPU 0) --blocks--> stream thread (5, CPU 1)
                                          survey: esdr_pfbq -> esdr_detq -> assembler
                                          channel: power detector (narrow.c)
                                              |  closed bursts (PSRAM pool)
                                              v
                                          decoder (8, CPU 0): BLE, 802.15.4, wideband
                                              |  unclaimed bursts      \
                                              v                         v
                                          generic (14, CPU 0)      packets, metadata
                                              |                         |
                                              v                         v
                                          pcapng (output.c) -> USB bulk IN (7, CPU 0)
host: tools/esdr_pcap.py (extcap) sets up, starts, copies; Wireshark, tools/esdr_burst.lua
```

### Threads and cores

- The WHY2025 badge (`boards/why2025_badge_esp32p4_hpcore.conf`) runs Zephyr SMP with pin-only
  scheduling, so a thread nobody pins stays on CPU 0.
- CPU 1 runs the stream thread and, at the lowest priority, a second generic analysis worker that
  takes the time the stream leaves (`CONFIG_APP_PCAP_GEN_WORKERS`).
- CPU 0 runs the reader, USB, the decoder, the generic analysis, the control queue, the shell and
  logging, and takes every interrupt and the tick (`CONFIG_APP_PCAP_STREAM_CPU`,
  `CONFIG_APP_PCAP_DECODE_CPU`).
- The other way round, with the decoders on CPU 1, the reader (which preempts the stream) and the
  stream overloaded CPU 0 at 40 MS/s: radio blocks dropped, USB starved, a third fewer Bluetooth LE
  packets ([Both cores](#both-cores-2026-10-27)).

#### PIE and pinning

- The stream thread is created suspended and pinned before it starts.
- PIE is switched on per core, and its vector, accumulator and loop registers are not saved on a
  context switch. A PIE thread that moved would trap on the other core or carry on with its
  registers; the rule is in [Chip notes](../../dev/chips.md).

#### Shared cache and cycle counters

- The cores share the L1 data cache: bursts change cores without cache maintenance.
- `mcycle` is per core, so the cycle statistics come from pinned threads.
- The EV board stays on one core. MicroPython on the badge runs both
  ([ESP32-P4: two CPUs](#esp32-p4-two-cpus)).

### Burst pool and access addresses

#### The pool

- `CONFIG_APP_PCAP_BURSTS` buffers of 128 KiB in PSRAM: 128 on the badge (16 MiB), 32 on the EV
  board.
- The survey's 40 channels hold one each while open, and the channelizer can keep the decoder
  waiting for some 12 ms, during which a busy band opens a few dozen bursts.
- 48 buffers lost a quarter of the survey's bursts; 128 lose about 1 %.

#### Access addresses

The Bluetooth LE access addresses the decoder looks for:

- the advertising one;
- the host's (`PCAP_REQ_ADD_AA`);
- those of CONNECT_IND PDUs seen, with their CRCInit, the four newest.

So connections set up in view are followed while their hops land in view.

## Survey at 40 MS/s

The C6's side of the 40 MS/s survey (2026-10-27: spare staging, admission, the rate bit and the
31 MHz low-pass, [Filters](../../radio/filters.md)) is in [Gapless receive](../../samples/rings.md). On
the P4:

- The P4 runs half the channels (M = 20 for 40, [Burst gating and detection](../../modem/burst-gating.md)), so that
  they keep their 2 MHz spacing and 4 MS/s.
- 16 channels would be M = 8, which the bank does not have: the start is refused.
- The survey decoded Bluetooth LE for the first time: 139 to 241 packets in 15 to 20 s, every CRC
  good, against none at 80 MS/s.
- 802.15.4 data frames (over a millisecond) still arrive cut.
- The P4 is the limit there: the C6 keeps twice the pairs (2.2 M a second), the filterbank takes
  some 100 cycles a pair (62 % of the CPU), and 15 % of the bursts find no buffer.

## Following 802.15.4

The follow mode (`PCAP_MODE_F_FOLLOW`, `src/follow.c`, the survey's decoder in `src/decoder.c`)
takes the capture to the channels where the survey sights 802.15.4 preambles. How preamble symbols
make a sighting, and how often noise makes one, is in [Burst gating and detection](../../modem/burst-gating.md).

### Stays

- The capture starts in the survey.
- After `survey_ms` at least (a sighting wakes the control thread) it goes to the channel with the
  most sightings, the newest among equals.
- A channel other than the last one followed goes first, so several networks take turns.
- A stay ends `channel_ms` after the last burst that showed a preamble, or at 4 times `channel_ms`
  however busy the channel: the survey's turn.
- Both times default to a second.
- Bursts of the other mode still queued after a switch do not count.

#### Requirements

- It needs the 802.15.4 decoder and 40 channels: `PCAP_REQ_START` fails otherwise.
- It tunes by the survey it runs: +-40 MHz around the center, the whole of 802.15.4 with the
  default 2440 MHz, or +-20 MHz at 40 MS/s.

### Measurements, 2026-11-04

On the badge, in the office, at 80 MS/s unless noted, the channel mode's rate 2 MS/s:

| Run | Result |
| --- | --- |
| No sender of ours, 30 s | 150 frames from the three networks in range (channels 11, 15, 25), where the plain survey decodes none; every stay brought frames |
| The S3 board sending 40 frames a second at -20 dBm, 300 on each of channels 15, 20, 12 and 22 in turn, default times, 45 s | 565 frames, 295 of them the S3's; channels 12 and 22 reached after 6 and 5 s, channel 20 missed altogether, while the networks in range had their turns |
| A stay that outlasted the S3 (the limit at 8 s then) | 291 of its 300 frames decoded |
| A sender right beside the badge, at 0 dBm | one frame in 50 made a whole sighting, three in 50 a half one |
| 180 s of quick switches (100 ms each) | 313 stays, no radio block dropped, no burst lost, the S3 on channel 20 decoded 3958 times |

- What is on the air competes for the same time: `channel_ms` trades a stay's length for how soon
  the next channel is seen.
- A sender beside the badge is harder: at 0 dBm the S3 opens six or more adjacent channels and goes
  out as a wideband record, which has no samples to look at.

## USB

- A vendor interface (class 0xFF) with one bulk IN endpoint, 512-byte packets at high speed
  (`src/usb_pcap.c`).
- The CDC-ACM shell and DFU of `lib/app_common/src/app_usb.c`.
- The USB IDs and product string are in [pcap](../../../apps/pcap/README.rst). How the P4's FIFOs are
  sized so that two bulk IN endpoints come up is in [Host transports](../../samples/transports.md).
- The image carries the repository's `VERSION`, as MicroPython does: MCUboot refuses a downgrade,
  so neither may fall behind the other.

### Vendor requests

- `esdr_proto.h`'s requests below 0x40 go to the C6. Frequency and gapless settings are kept and
  applied at the start; `ESDR_REQ_SET_CHANNELIZER` sets the bank.
- The app's own start at 0x40 (`src/pcap_proto.h`): `START`, `STOP`, `SET_TIME`, `SET_DECODERS`,
  `GET_STATS`, `ADD_AA`, `SET_MODE`.
- The host leaving (interface disabled) stops the capture.

## Measurements on the badge

The first build, then both cores, then a second analysis worker.

### The first build, 2026-10-26 and 27

Built on the badge (P4 v1.0 at 360 MHz, C6 running osmosdr serial), measured with the host tool
and tshark, 15 s each.

#### Advertising channel 37

Channel mode, 2402 MHz, automatic gain:

- 2346 Bluetooth LE packets, every CRC good.
- 0 of 4568 bursts lost.
- 1015 bursts analyzed, 1229 filling the channel.
- Before the paced receive's fix: 313 and 334 packets from some 25 advertisers.

#### 802.15.4 channel 25

Channel mode, 2475 MHz, an S3 on the desk sending 400 test frames 20 ms apart:

- 393 decoded.
- 158 frames of a Zigbee network in range: ACKs, data requests, ZigBee commands.
- tshark dissects them through the TAP header.

#### Survey at 2440 MHz

- 18 552 bursts, 220 lost (1.2 %).
- 6785 wideband, 8852 analyzed, 3635 recorded unanalyzed.
- 83 to 91 cycles a pair in the filterbank.
- No Bluetooth LE packet whole.

#### 40 MS/s survey

2440 MHz, the PHY's 20 MHz mode, 31 MHz low-pass, 20 s:

- 241 Bluetooth LE packets, every CRC good.
- 28 887 bursts, 4303 lost (15 %).
- 102 cycles a pair in the filterbank (M = 20), at twice the 80 MS/s survey's pairs.
- The PIE kernels give the C ones' outputs bit for bit at every M, 20 included (run on the badge).

### Both cores, 2026-10-27

Zephyr SMP; an S3 sending 802.15.4 frames on channel 25, 30 s per run, two runs of each image
alternated, the same sources and runtime statistics in each:

| survey | image | bursts | lost | BLE, CRC good | analyzed | radio blocks dropped |
|---|---|---|---|---|---|---|
| 40 MS/s | one core | 32 560, 34 947 | 6325, 8008 | 314, 295 | 1303, 890 | 0 |
| 40 MS/s | decoders on CPU 1 | 46 891, 46 846 | 1085, 68 | 215, 205 | 17 216, 16 766 | 1880, 1796 |
| 40 MS/s | stream on CPU 1 | 39 935, 45 094 | 16, 0 | 353, 325 | 7170, 7307 | 0 |
| 80 MS/s | one core | 16 400, 26 699 | 43, 215 | 0 | 9721, 12 863 | 0 |
| 80 MS/s | stream on CPU 1 | 32 789, 33 504 | 0, 0 | 0 | 12 716, 13 428 | 0 |

#### Stream on CPU 1

- With the stream thread alone on CPU 1 the filterbank costs 78 cycles a pair (wall clock; on one
  core the reader's preemption made it 98 to 101).
- That leaves CPU 1 46 to 51 % idle at 40 MS/s, 77 % at 80 MS/s.
- CPU 0 carries the reader (29 %), the decoder (23 to 25 %) and the generic analysis in the rest.

#### Decoders on CPU 1

- CPU 0 had the stream (66 %) and the reader (28 %).
- The reader's preemption and the generic analysis' traffic through the shared L1 data cache took
  the filterbank to 141 to 145 cycles a pair (without the analysis 128).
- 5 % of the radio blocks were dropped and the USB threads starved (output records dropped): fewer
  packets decoded than on one core.

### Detector bench notes

Bench figures behind [Burst gating and detection](../../modem/burst-gating.md), moved here from
that guide.

- The channel detector's minimum of 3 loud blocks: the receiver's noise made thousands of
  one-block blips a second (2026-10-27: 59 000 bursts in 15 s, 99.7 % shorter than 64 us).
- Sample by sample the channel detector took 54 % of the CPU at 2 MS/s, the decoders the rest, and
  the pool ran dry; with whole blocks it takes 25 %.
- Holes: a channel held open over a hole in the C6's stream would fill its burst with zeros (it
  did: 1.5 M cycles a burst and thousands lost, 44 000 after).
- Preamble sightings, at the desk, in 25 s: two symbols in a row came once on an otherwise empty
  channel, three once on another.
- Without the BLE gates the decoder spent 98 000 cycles a burst on noise and lost a tenth of them
  (the survey's 32 us scraps, marked as cut by the C6's drops, ran it 13 000 times in 15 s), and
  the 40 MS/s survey lost a third of its bursts.
- Width sorting at the desk: wide windows found few.
- The angle step (`dec_angle()`) gives bit for bit the angle of the step it replaced. On the S3 the decoder took 23.9 ms on the fixed stream before the quotient `quou`; [Burst gating and detection](../../modem/burst-gating.md) has the value now.
- The generic analysis found the bursts that fill the channel unknown or wideband, with a median bandwidth of 1.8 MHz of 2.
