# Bundled apps: Data link and Pcap

<!-- nav-start -->
Previous: [The esdr module and bench scripts](esdr-module.md) · Up: [micropython reference](index.md) · Next: [Bundled apps: Scan](apps-scan.md)
<!-- nav-end -->

Part of the reference of [micropython](../../../apps/micropython/README.rst); the other pages are [Launcher and apps](launcher.md), [GRC blocks and packet flowgraphs](grc-blocks.md), [The esdr module and bench scripts](esdr-module.md), [Bundled apps: Scan](apps-scan.md), [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md), [Boards: VIEWE ESP32-S31](boards-s31.md).

## Data link

`eggs/datalink` sends text messages between two boards running it, or a board and a GNU Radio
peer running the same flowgraph. The flowgraph is GNU Radio's packet chain
([Packet flowgraphs](grc-blocks.md#packet-flowgraphs)) around an embedded Python block, the link layer, which runs as it is on
the board and in GNU Radio.

### Modulation

2-GFSK at 250 kS/s, 25 kbaud (10 samples a symbol), +-25 kHz deviation, BT 0.5.

### Frame

- `header_format_default`'s header: a 64-bit access code (a 32-bit `0101` preamble and a
  balanced sync word), then the length twice;
- kind;
- the sender's id (2 bytes);
- a sequence number;
- the text (up to 40 bytes) or, in an acknowledgement, the SNR the receiver measured;
- CRC-32 (little-endian) and two padding bytes.

A short message takes about 12 ms on the air.

### Stop and wait

- A message goes again after 0.4 to 0.6 s without an acknowledgement, five times at most.
- A repeated message is acknowledged again and shown once.
- Auto sends a numbered message every 2 s (+-20 %).

### Screens

The Link tab: the text to send (turn to it, press, turn, press), Send, Auto, and four lines:

- RX: the last message heard (sender id, number, text);
- TX: messages sent, acknowledged, sent again and lost;
- Link: the SNR, level and carrier offset of the last frame and frames whose CRC failed;
- Peer: the SNR the peer measured, the round trip time and this board's id (random at every
  start).

The Radio tab: frequency (2.401 to 2.482 GHz), transmit gain step (8 by default: through the
bench's RF switch the S3's weakest step does not reach the C5) and receive gain.

### Bench results

- An S3 and the C5 through the RF switch, gain step 8 both ways: every message acknowledged one
  way and the other, an occasional repeat. Both in Auto with texts: about one message in 30 lost
  to collisions. Round trip about 0.3 s.
- The VIEWE ESP32-S31 with a XIAO ESP32S3 running Data link too, both in Auto for a minute: 28
  and 27 messages, each acknowledged, none lost, none bad.

`tests/host/test_datalink.py` runs the export with the stand-ins against a simulated peer,
`tests/host/test_fsk.py` the modem.

## Pcap

`eggs/pcap` runs [pcap](../../../apps/pcap/README.rst)'s packet capture on the board's own radio, its
packets in a table. It is not a GRC export: a packet list is no flowgraph.

### Capture

- One channel at 2 MS/s: Bluetooth LE advertising 37, 38, 39 or 802.15.4 11 to 26.
- The detector of apps/pcap's channel mode cuts it into bursts. apps/pcap's decoders run over
  each burst (`cmod/esdr_pcap.c`, `cmod/esdr_pcap_core.c`): Bluetooth LE packets (LE 1M),
  802.15.4 frames, and for the rest the generic analysis's record of modulation, symbol rate
  and bits.
- Two bursts a pass, none while the capture is behind; the others are recorded with the
  detector's numbers.
- The packets are apps/pcap's records byte for byte, with their metadata comment.
- On the S3 in multiapp (the XIAO, the Communicator), the S31 (the VIEWE board) and the P4 (the
  WHY2025 badge) an engine of threads captures and decodes (`esdr.pcap_start()`,
  `esdr.pcap_take_pkts()`).
- Elsewhere the radio receives into a ring in the heap (`esdr.rx_start(wrap=True)`) and each
  pass detects and decodes what came (`esdr.pcap_feed()`).
- The standalone S3 image has no Pcap app.

[pcap internals](../pcap-internals.md) describes the engine on each platform.

### The table

- `eggs/pcap/pcap_view.py`; its dissector runs as C on the board, `esdr.pcap_dissect()`,
  which a host test holds to the Python one.
- Newest first: time since the start, level (dBFS), protocol, source, type and, where the
  display is wide enough, destination, length, channel and information (the device's name and
  manufacturer, a sequence number, a symbol rate).
- A type ends in `!` when the CRC failed.
- The bar at the table's right edge selects a row (the knob: turn to it, press, turn; a finger:
  drag); the lines below the table show it whole.

### Filters, groups and sorts

- Show: decoded packets with a good CRC (the default), all, Bluetooth LE, 802.15.4, the burst
  records, those with a bad CRC, or the packets of the source of the row selected when Source is
  chosen.
- Group makes a row per source, type, protocol or channel: its count, last time, loudest packet,
  bytes and the newest packet's information; the selected group's line shows its types and how
  many of each.
- Sort orders packets or groups: newest, oldest, loudest, longest on the air, most packets (the
  sources with the most first, when not grouped), source, type.

### Gain, Save and Hold

- Gain: automatic or a fixed index.
- Save writes the packets kept (1500 at most) to the SD card as `/SD:/pcap/esdr-NNN.pcapng`: a
  section header, apps/pcap's three interfaces (Bluetooth LE 256, 802.15.4 TAP 283, bursts 147
  for `apps/pcap/tools/esdr_burst.lua`) and a packet block each. Wireshark reads it as it
  reads apps/pcap's stream.
- Hold stops the table from changing while the capture goes on.

### Small displays

- Without a display the packets print on the console as lines of the table.
- A short display (the Communicator's 428 x 142) has two tabs: Packets, the table under the tab
  bar, and Setup, the choosers and buttons.
- A packet's fields are read from its record when something first needs them (a shown row, a
  filter, a group, a sort by source or type): some 2 ms a packet on the S3, and most records of
  a busy band are never looked at.

### Pcap measurements and tests

- [pcap internals](../pcap-internals.md) has the measurements on the XIAO
  ESP32S3 and the Communicator (2026-11-09).
- `tests/host/test_pcap_egg.py`: the capture's C (built with the host compiler) on synthetic
  Bluetooth LE and 802.15.4 streams, the detector and the decoders apart with the pool and the
  triage, the dissector, the filters, groups and sorts, and the app on a fake radio (with and
  without the engine, the short display's tabs), Save's pcapng read back.
- `tests/host/test_ring_stage.py`: the ring stage.

<!-- nav-start -->
Previous: [The esdr module and bench scripts](esdr-module.md) · Up: [micropython reference](index.md) · Next: [Bundled apps: Scan](apps-scan.md)
<!-- nav-end -->
