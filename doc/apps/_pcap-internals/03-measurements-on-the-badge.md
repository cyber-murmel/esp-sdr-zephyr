## Measurements on the badge

This section is the log of the page. Entries with a date come first, oldest first. Entries without a date follow: the detector notes, then the P4 comparison. Figures are measured (M) on the badge unless marked.

| Entry | Date | Headline | Grade |
| --- | --- | --- | --- |
| [The first build](#the-first-build-2026-10-26-and-27) | 2026-10-26 and 27 | 2346 Bluetooth LE packets on channel 37 in 15 s, every CRC good | M |
| [Both cores](#both-cores-2026-10-27) | 2026-10-27 | with the stream thread on CPU 1, almost no bursts lost at 40 MS/s | M |
| [A second analysis worker](#a-second-analysis-worker-2026-11-03) | 2026-11-03 | two workers analyzed more than twice as many bursts at 40 MS/s | M, D |
| [Following 802.15.4](#following-802154-2026-11-04) | 2026-11-04 | the follow mode decoded 150 frames from three networks where the plain survey decodes none | M |
| [Measurements, 2026-11-09](#measurements-2026-11-09) | 2026-11-09 | packets in 15 to 20 s on the S3, S31 and P4 boards, step by step | M |
| [Wideband bench log](#wideband-bench-log-2026-11-10) | 2026-11-10 | 127 000 bursts closed, sent as 16 962 records | M |
| [Detector bench notes](#detector-bench-notes) | mostly undated | bench figures behind the detector's gates | M |
| [One CPU against two](#one-cpu-against-two-on-the-p4-date-not-recorded) | not recorded | the P4 engine on one CPU and on two | M |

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
- 102 cycles a pair in the filterbank (decimation 20), at twice the 80 MS/s survey's pairs.
- The PIE kernels give the C ones' outputs bit for bit at every decimation, 20 included (run on the badge).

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

### A second analysis worker, 2026-11-03

Summary: at 40 MS/s the second worker on CPU 1 analyzed more than twice as many bursts (D) and used up CPU 1's idle time, with no burst lost and no radio block dropped (M).

A second generic analysis worker on CPU 1: the same overlay, ambient traffic, 30 s runs, one and
two workers alternated, at 40 MS/s:

| | One worker | Two workers |
| --- | --- | --- |
| Bursts analyzed | 5874 and 6356 | 13 827 and 14 067 |
| Skipped | 35 105 and 27 950 | 22 365 and 22 311 |
| Filterbank, cycles a pair | 81 to 83 | 83 to 85 |
| CPU 1 idle | 46 to 58 % | 4 to 7 % |

- No burst was lost and no radio block dropped either way.
- At 80 MS/s one worker already analyzed nearly everything: 655 to 2033 skipped, 213 to 1070 with
  two.

### Following 802.15.4, 2026-11-04

Measured (M) on the badge, in the office, at 80 MS/s unless noted, the channel mode's rate 2 MS/s:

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

### Measurements, 2026-11-09

#### XIAO ESP32S3

multiapp, an office full of Wi-Fi, channel 37, automatic gain. Bluetooth LE packets at each step:

| Step | Packets | Before |
| --- | --- | --- |
| The detector alone on its thread | 1207 in 15 s | 347 |
| The detector alone, the display drawing | 1551 in 20 s | 222 |
| The decoders on their thread | 2088 in 15 s | |
| The decoders on their thread, the display drawing | some 2400 in 20 s | |
| The multiapp image's PSRAM at 80 MHz, the display drawing | 2914 in 20 s | |
| The packets made in C | 3412 | |
| The records of numbers alone shed while the ring is half full | 3758 in 20 s | |

- The "before" counts are the [first version](#the-first-version)'s.
- Detector alone: the ring lost no input.
- Detector alone: the detector took 37 % of CPU 0 and the decoders 18 %.
- Detector alone, the display drawing: the table drew 3 frames a second.
- PSRAM at 80 MHz: 40 before; the modules, MicroPython and the decoders among them run from it.
- Packets made in C: the table redrawn 1.8 times a second while the loop spent a quarter of its
  time waiting.
- The packets were advertising, scan requests and responses, extended advertising and named
  devices.
- 802.15.4 decodes on 11, 15 and 25, the networks in range: acknowledgements, data frames and
  commands.

#### XIAO ESP32S3 buffers

The two accounts of the runs, side by side:

- One account: CPU 0 is the limit; in the busiest moments some 5000 bursts in 15 s find no free
  buffer (mostly the band's Wi-Fi edges, among them some packets).
- The other: with the decoders on their thread and the analyses capped, no burst was without a
  buffer (some 5000 in 15 s before).

A busier hour:

- The ring of packets filled: 1023 bursts without a buffer in 20 s, the decoders waiting 127 times.
- With the records of numbers alone shed (the table's last row): 272 of them shed.
- With them shed: no burst without a buffer and no wait.

#### Other boards

- The Communicator badge: 584 packets in 20 s with its display (detector thread only), more noise
  bursts at its receiver.
- The VIEWE board: 3530 to 3704 in 20 s with its display (800 by 480), no burst without a buffer,
  the stream gapless.
- The WHY2025 badge's P4, no display: 1407 to 1635 in 15 s on one CPU, all of the stream seen, 12
  bursts without a buffer (228 before the shedding). On two CPUs see
  [ESP32-P4: two CPUs](#esp32-p4-two-cpus).

### Wideband bench log, 2026-11-10

The check of [Every channel of a wideband stream](../pcap/wideband.md#check) ran on the VIEWE board and a host (Intel i7-12700H), at the desk. The channels closed 127 000 bursts, which went out as 16 962 records (M).

### Detector bench notes

Bench figures behind [Burst gating and detection](../../modem/burst-gating.md).

- The channel detector's minimum is 3 loud blocks. The receiver's noise made thousands of
  one-block blips a second (measured on 2026-10-27: 59 000 bursts in 15 s, 99.7 % shorter than
  64 us).
- Sample by sample the channel detector took 54 % of the CPU at 2 MS/s, the decoders the rest, and
  the pool ran dry; with whole blocks it takes 25 %.
- Holes: a channel held open over a hole in the C6's stream would fill its burst with zeros. It
  did: 1.5 M cycles a burst and thousands lost, 44 000 after.
- Preamble sightings, at the desk, in 25 s: two symbols in a row came once on an otherwise empty
  channel, three once on another.
- Without the BLE gates the decoder spent 98 000 cycles a burst on noise and lost a tenth of them.
  The survey's 32 us scraps, marked as cut by the C6's drops, ran it 13 000 times in 15 s.
- Without the gates the 40 MS/s survey lost a third of its bursts.
- Width sorting at the desk: wide windows found few.
- The angle step (`dec_angle()`) gives bit for bit the angle of the step it replaced.
- On the S3 the decoder took 23.9 ms on the fixed stream before the quotient `quou`. [Burst gating and detection](../../modem/burst-gating.md) has the value now.
- The generic analysis found the bursts that fill the channel unknown or wideband, with a median bandwidth of 1.8 MHz of 2.

### One CPU against two on the P4, date not recorded

Alternated runs of 15 s, the same hour, ambient traffic, the engine of [ESP32-P4: two CPUs](#esp32-p4-two-cpus):

| | One CPU | Two CPUs |
| --- | --- | --- |
| Bluetooth LE packets | 778 to 962 | 727 to 1221 |
| Bursts without a buffer | 0 to 1652 | none in 7 of 8 runs |
| CPU time of the threads | 8.3 to 10.1 s (preempted by the link: wall time) | 4.6 to 5.7 s of CPU 1 |

- One run (of 8) lost input (9 gaps) and stalled the loop for 1.1 s, unexplained.
- Flash writes during a capture cost some 15 gaps on either image.
