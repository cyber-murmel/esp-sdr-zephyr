### A second analysis worker, 2026-11-03

A second generic analysis worker on CPU 1: the same overlay, ambient traffic, 30 s runs, one and
two workers alternated, at 40 MS/s:

| | One worker | Two workers |
| --- | --- | --- |
| Bursts analysed | 5874 and 6356 | 13 827 and 14 067 |
| Skipped | 35 105 and 27 950 | 22 365 and 22 311 |
| Filterbank, cycles a pair | 81 to 83 | 83 to 85 |
| CPU 1 idle | 46 to 58 % | 4 to 7 % |

- No burst was lost and no radio block dropped either way.
- At 80 MS/s one worker already analysed nearly everything: 655 to 2033 skipped, 213 to 1070 with
  two.

## On the board's own radio

`apps/micropython/eggs/pcap` (the Pcap section of [micropython](../../../apps/micropython/README.rst))
runs the channel mode on a MicroPython board's own radio. It shows the packets in a table with
filters, groups and sorts; Save writes them as pcapng with this app's interfaces and records.

### The capture core

- `apps/micropython/cmod/esdr_pcap_core.c` is `src/narrow.c`'s detector on int16 samples and
  `src/decoder.c`'s order of decoders and gates for one channel.
- It runs at once on each closed burst, with no threads, queues or pool: the caller feeds samples
  and collects the call's packets.
- The decoders, `src/records.c` and `src/pcapng.c` are this app's own files, built into the
  MicroPython image.
- The generic analysis takes at most two bursts a feed, none while the capture is behind. The
  others go out as records of their metadata (`PCAP_BF_SKIPPED`), a band filling the channel as a
  wideband record, as in this app.

#### Boards with the engine

- The engine (below) runs on the S3 in multiapp (the XIAO, the Communicator), the S31 (the VIEWE
  board) and the P4 (the WHY2025 badge).
- Elsewhere the radio receives into a ring in the heap (`esdr.rx_start(wrap=True)`), and each pass
  of the display loop detects and decodes what came (`esdr.pcap_feed()`).
- The standalone S3 image has no room for the ring's decimation by 4, and no Pcap app.

### ESP32-S3: the ring stage

#### The first version

- The S3 has no filtered 2 MS/s: it receives every fourth pair of its 16 MS/s ring, two of those
  averaged (`esdr.PACKET_RATES`; multiapp only).
- Its first version read the samples from a ring in the MicroPython heap at every pass of the
  display loop, and the S3 kept only part of the stream.
- The ring lost 8 to 20 % of its input whenever the other core ran at all: the two cores share the
  cache in front of flash and PSRAM, and the ring's sink wrote PSRAM. Idle it lost none at 2 MS/s,
  and an eighth at the undivided 4 MS/s.
- The detector cost some 90 cycles a sample reading that ring, and with the display drawing the
  loop read about a tenth of the stream.

#### The engine

So on the S3 it runs as in this app, in threads (`esdr.pcap_start()`):

- The ring's sink writes SRAM bank 2 from IRAM, so that the radio's CPU touches no flash or PSRAM.
  That is `lib/esp_sdr`'s ring stage, in [Gapless receive](../../samples/rings.md).
- A thread on CPU 0 above MicroPython runs the detector there and closes the bursts into a pool:
  5 ms buffers in PSRAM, 48, more where the heap leaves 6 MB besides, 128 at most, fewer where it
  has no room; a queue each way, one thread at each end.
- A second thread at MicroPython's priority decodes them into a ring of packets in the state
  (128 KiB), which the display loop collects (`esdr.pcap_take_pkts()`).
- Each packet is made a `pcap_view.Pkt` in C, dissected, its attributes in one allocation. Added
  one at a time from Python they grew the object's table eight times, each regrowth a search of a
  fragmented heap, 600 us a packet on the XIAO.

#### Keeping up

- The decoder thread yields after every burst. The time slices did not take the CPU from it, and
  with the pool full a take that made room left it decoding until the ring was full again.
- A burst no decoder takes goes over as its numbers alone when it fills the channel (a wideband
  record) or while half the pool is in use, and its buffer stays free.
- The generic analysis takes four of the others a second at most, some 15 ms each on the S3.
- While the ring of packets is half full, such records of numbers alone stay out of it (`shed` in
  `pcap_stats()`). They were most of what filled it, and a full ring stopped the decoders until the
  pool overflowed.
- The ring fills because the display loop takes packets slower than a busy band brings them: some
  650 records a second, 0.3 ms each on the XIAO.
- A pass of the loop takes packets for 150 ms at most.
- The detector reads a sample as one word, shifted to full scale in place: 35 cycles a sample,
  against 43 for an int16 loop with a shift pass and `memcpy()` calls.

### ESP32-S31: CIC on the dump ring

The S31 (the VIEWE board) has the same engine on its dump ring: a gapless 2 MS/s stream decimated
into the ring stage in the capture bank, from IRAM. The decimator, the choice of memory, the LO's
side and the VIEWE's counts are in [Gapless receive](../../samples/rings.md).

### ESP32-P4: two CPUs

The P4 (the WHY2025 badge) has the engine too:

- The link's parser fills the receive ring in the heap (`esdr.pcap_start(state, ring)`,
  `esdr.PCAP_RING_MIN` samples at least), with a hole log and a published count as the stage has
  (`esdr_remote_rx_peek()`).
- The detector reads it in place at priority 9, the decoders below it.
- Fed from the display loop, the detector saw 68 % of the stream (the loop fell behind its ring 9
  times in 15 s); with the engine all of it.

#### Two CPUs

- On one CPU the two threads took some 74 % of it in a busy band, and a busy moment overflowed the
  pool.
- The badge's MicroPython image now runs both CPUs (SMP, pin-only, as apps/pcap): the detector and
  the decoders on CPU 1; MicroPython, the link's reader and parser and USB on CPU 0.
- The parser orders its stores of a block after the count it published last, and the detector its
  reads before its look at the count. So a block the parser is storing on the other CPU stays
  within the reader's slack.
- The gapless channelizer (`esdr_gl.c`, PIE) runs on CPU 1 as well, switching PIE on there itself:
  68 to 73 cycles a pair, nothing dropped at 8 MB/s kept.

#### One CPU against two

Alternated runs of 15 s, the same hour, ambient traffic:

| | One CPU | Two CPUs |
| --- | --- | --- |
| Bluetooth LE packets | 778 to 962 | 727 to 1221 |
| Bursts without a buffer | 0 to 1652 | none in 7 of 8 runs |
| CPU time of the threads | 8.3 to 10.1 s (preempted by the link: wall time) | 4.6 to 5.7 s of CPU 1 |

- One run (of 8) lost input (9 gaps) and stalled the loop for 1.1 s, unexplained.
- Flash writes during a capture cost some 15 gaps on either image.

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
  the stream without a gap.
- The WHY2025 badge's P4, no display: 1407 to 1635 in 15 s on one CPU, all of the stream seen, 12
  bursts without a buffer (228 before the shedding). On two CPUs see
  [ESP32-P4: two CPUs](#esp32-p4-two-cpus).
